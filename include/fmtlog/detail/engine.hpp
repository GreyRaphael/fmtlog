#pragma once

#include "fmtlog/config.hpp"
#include "fmtlog/detail/clock.hpp"
#include "fmtlog/detail/codec.hpp"
#include "fmtlog/detail/pattern.hpp"
#include "fmtlog/detail/registry.hpp"
#include "fmtlog/detail/sink.hpp"
#include "fmtlog/detail/spsc_queue.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <source_location>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#elif defined(__APPLE__)
#  include <pthread.h>
#elif defined(__linux__)
#  include <sys/syscall.h>
#  include <unistd.h>
#endif

namespace fmtlog::detail {

template <typename Rep, typename Period>
FMTLOG_ALWAYS_INLINE int64_t to_ns(std::chrono::duration<Rep, Period> d) noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count();
}

template <std::integral T>
FMTLOG_ALWAYS_INLINE int64_t to_ns(T ns) noexcept {
  return static_cast<int64_t>(ns);
}

struct ThreadBuffer
{
  SPSCVarQueue queue;
  std::atomic<bool> should_deallocate{false};
  std::atomic<uint32_t> ref_count{2}; // 1 for TLS owner, 1 for Engine

  std::mutex name_mutex;
  std::atomic<uint32_t> name_ver{1};
  char name[64]{};
  uint8_t name_len{0};

  void release_ref() noexcept {
    if (ref_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      delete this;
    }
  }
};

struct ThreadBufferOwner
{
  ThreadBuffer* tb{nullptr};

  ~ThreadBufferOwner() {
    if (tb != nullptr) {
      tb->should_deallocate.store(true, std::memory_order_release);
      tb->release_ref();
      tb = nullptr;
    }
  }
};

class Engine;

inline constinit std::atomic<bool> g_destroyed{false};
inline constinit std::atomic<Engine*> g_fast_engine{nullptr};
inline constinit std::atomic<Level> g_current_level{Level::Info};
inline constinit thread_local ThreadBuffer* g_tls_buffer = nullptr;

class Engine
{
public:
  static Engine& instance() {
    static Engine inst;
    return inst;
  }

  static FMTLOG_ALWAYS_INLINE Engine* fast_instance() noexcept {
    Engine* eng = g_fast_engine.load(std::memory_order_acquire);
    return (eng != nullptr) ? eng : try_instance();
  }

  static Engine* try_instance() noexcept {
    return g_destroyed.load(std::memory_order_acquire) ? nullptr : &instance();
  }

  static FMTLOG_ALWAYS_INLINE bool check_level_fast(Level lv) noexcept {
#ifdef FMTLOG_NO_CHECK_LEVEL
    (void)lv;
    return !g_destroyed.load(std::memory_order_relaxed);
#else
    return static_cast<uint8_t>(lv) >=
           static_cast<uint8_t>(g_current_level.load(std::memory_order_relaxed));
#endif
  }

  Engine() {
    tscns_.init();
    g_current_level.store(Level::Info, std::memory_order_relaxed);
    uint64_t errs = 0;
    sink_.set_file(stdout, false, membuf_, errs);
    record_sink_errors(errs);

    thread_buffers_.reserve(16);
    bg_thread_buffers_.reserve(16);
    membuf_.reserve(sink_.flush_buf_size + 4096);
    std::memset(membuf_.data(), 0, membuf_.capacity());
    g_fast_engine.store(this, std::memory_order_release);
  }

  ~Engine() {
    shutdown();
    g_fast_engine.store(nullptr, std::memory_order_release);
    g_destroyed.store(true, std::memory_order_release);
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    release_all_buffers_locked();
    registry_.release_rate_limits();
  }

  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  void apply_config(const Config& cfg) {
    stop_polling();
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    set_level(cfg.level);
    flush_on(cfg.flush_on);
    set_flush_delay(cfg.flush_delay);
    set_flush_buf_size(cfg.flush_buf_size);
    if (cfg.header_pattern != nullptr) {
      pattern_.compile(cfg.header_pattern);
    }
    set_callback(cfg.callback, cfg.callback_min_level, cfg.callback_user_data);
    set_queue_full_callback(cfg.queue_full_callback, cfg.queue_full_user_data);

    uint64_t errs = 0;
    if (cfg.filename != nullptr) {
      sink_.open_path(cfg.filename, cfg.truncate, cfg.rotate, membuf_, errs);
    }
    else if (cfg.file != nullptr) {
      sink_.set_file(cfg.file, cfg.manage_file, membuf_, errs);
    }
    else {
      sink_.set_rotate(cfg.rotate, membuf_, errs);
    }
    record_sink_errors(errs);

    if (cfg.auto_start) {
      start_polling(cfg.poll_interval);
    }
  }

  void shutdown() {
    stop_polling();
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    g_current_level.store(Level::Off, std::memory_order_release);
    poll_locked(true);
    uint64_t errs = 0;
    sink_.close(membuf_, errs);
    record_sink_errors(errs);
  }

  void set_level(Level lv) noexcept { g_current_level.store(lv, std::memory_order_release); }
  Level get_level() const noexcept { return g_current_level.load(std::memory_order_acquire); }

  void preallocate() noexcept {
    if (g_destroyed.load(std::memory_order_acquire) || g_tls_buffer != nullptr) return;
    auto* new_tb = new (std::nothrow) ThreadBuffer();
    if (new_tb == nullptr) [[unlikely]] {
      return;
    }
    uint64_t tid = 0;
#ifdef _WIN32
    tid = static_cast<uint64_t>(::GetCurrentThreadId());
#elif defined(__APPLE__)
    ::pthread_threadid_np(nullptr, &tid);
#elif defined(__linux__)
    tid = static_cast<uint64_t>(::syscall(SYS_gettid));
#else
    tid = static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
    auto res = fmt::format_to_n(new_tb->name, sizeof(new_tb->name) - 1, "{}", tid);
    new_tb->name_len = static_cast<uint8_t>(res.size);
    new_tb->name[new_tb->name_len] = '\0';

    g_tls_buffer = new_tb;
    tls_owner().tb = new_tb;

    std::lock_guard<std::mutex> guard(buffer_mutex_);
    thread_buffers_.push_back(new_tb);
    has_new_thread_buffers_.store(true, std::memory_order_release);
  }

  void set_thread_name(const char* name) noexcept {
    preallocate();
    ThreadBuffer* tb = g_tls_buffer;
    if (tb == nullptr) return;
    fmt::string_view sv = (name != nullptr) ? fmt::string_view(name) : fmt::string_view("");
    std::lock_guard<std::mutex> lk(tb->name_mutex);
    std::size_t len = std::min(sv.size(), sizeof(tb->name) - 1);
    if (len > 0) std::memcpy(tb->name, sv.data(), len);
    tb->name[len] = '\0';
    tb->name_len = static_cast<uint8_t>(len);
    tb->name_ver.fetch_add(1, std::memory_order_release);
  }

  void set_log_file(const char* filename, bool truncate, const RotateConfig& rotate = {}) {
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    uint64_t errs = 0;
    sink_.open_path(filename, truncate, rotate, membuf_, errs);
    record_sink_errors(errs);
  }

  void set_rotate(const RotateConfig& rotate) {
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    uint64_t errs = 0;
    sink_.set_rotate(rotate, membuf_, errs);
    record_sink_errors(errs);
  }

  void set_log_file(std::FILE* fp, bool manage) {
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    uint64_t errs = 0;
    sink_.set_file(fp, manage, membuf_, errs);
    record_sink_errors(errs);
  }

  void close_log_file() noexcept {
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    uint64_t errs = 0;
    sink_.close(membuf_, errs);
    record_sink_errors(errs);
  }

  void set_header_pattern(const char* pattern) {
    HeaderPattern compiled;
    compiled.compile(pattern != nullptr ? fmt::string_view(pattern) : fmt::string_view(""));
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    pattern_ = std::move(compiled);
  }

  void set_flush_delay(std::chrono::nanoseconds delay) noexcept {
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    sink_.flush_delay_ns = delay.count();
  }

  void set_flush_buf_size(uint32_t bytes) noexcept {
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    sink_.flush_buf_size = bytes;
    membuf_.reserve(static_cast<std::size_t>(bytes) + 4096);
  }

  void flush_on(Level lv) noexcept {
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    sink_.flush_log_level = lv;
  }

  void set_callback(LogCallback cb, Level min_level, void* user_data = nullptr) noexcept {
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    log_cb_ = cb;
    min_cb_level_ = min_level;
    log_cb_user_data_ = user_data;
  }

  void set_queue_full_callback(QueueFullCallback cb, void* user_data) noexcept {
    std::lock_guard<std::mutex> lk(qfull_cb_mutex_);
    q_full_cb_ = cb;
    q_full_cb_arg_ = user_data;
  }

  void poll(bool force_flush = false) {
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    poll_locked(force_flush);
  }

  void start_polling(std::chrono::nanoseconds interval) noexcept {
    stop_polling();
    poll_interval_ns_.store(interval.count(), std::memory_order_relaxed);
    {
      std::lock_guard<std::mutex> lk(wake_mutex_);
      stop_requested_ = false;
    }
    polling_thread_ = std::thread([this]() { polling_loop(); });
  }

  void stop_polling() noexcept {
    if (!polling_thread_.joinable()) return;
    {
      std::lock_guard<std::mutex> lk(wake_mutex_);
      stop_requested_ = true;
    }
    wake_cv_.notify_all();
    polling_thread_.join();
  }

  Stats stats() const noexcept {
    return Stats{
      logged_.load(std::memory_order_relaxed),
      dropped_.load(std::memory_order_relaxed),
      write_errors_.load(std::memory_order_relaxed),
    };
  }

  SiteRegistry& registry() noexcept { return registry_; }
  TSCNS& tscns() noexcept { return tscns_; }

  template <typename... Args>
  FMTLOG_ALWAYS_INLINE void log(uint32_t log_id, int64_t tsc, Level lv, Args&&... args) noexcept {
    (void)lv;
    constexpr std::size_t kCstrCount = fmt::detail::count<(CStringArg<Args>)...>();
    std::size_t cstring_sizes[kCstrCount > 0 ? kCstrCount : 1]{};
    std::size_t payload_sz = sizeof(int64_t) + measure_args<0>(cstring_sizes, args...);

    auto* header = try_alloc_slot(payload_sz);
    if (header == nullptr) [[unlikely]] {
      return;
    }

    auto alloc_sz = static_cast<uint32_t>(payload_sz);
    char* out = header->payload();
    std::memcpy(out, &tsc, sizeof(int64_t));
    out += sizeof(int64_t);

    if constexpr (can_encode_nothrow<Args...>()) {
      encode_args<0>(cstring_sizes, out, std::forward<Args>(args)...);
      header->log_id = log_id;
    }
    else {
      try {
        encode_args<0>(cstring_sizes, out, std::forward<Args>(args)...);
        header->log_id = log_id;
      }
      catch (...) {
        header->log_id = SiteRegistry::kDroppedLogId;
        dropped_.fetch_add(1, std::memory_order_relaxed);
      }
    }
    header->publish(alloc_sz);
  }

  template <typename... Args>
  FMTLOG_ALWAYS_INLINE static void log_macro(std::atomic<uint32_t>& site_id,
                                              const std::source_location& loc, Level lv,
                                              fmt::format_string<FormatArgType<Args>...> fmt_str,
                                              Args&&... args) noexcept {
    Engine* eng = fast_instance();
    if (eng == nullptr) [[unlikely]] {
      return;
    }
    uint32_t id = site_id.load(std::memory_order_acquire);
    if (id == 0) [[unlikely]] {
      try {
        std::string unnamed = unname_format(fmt_str.str, args...);
        FormatToFn fn = format_to_buffer<Args...>;
        if constexpr (sizeof...(Args) == 0) {
          if (std::string_view(unnamed).find_first_of("{}") == std::string_view::npos) {
            fn = format_to_plain_text;
          }
        }
        eng->registry_.register_site(site_id, fn, loc, lv, std::move(unnamed));
        id = site_id.load(std::memory_order_acquire);
      }
      catch (...) {
        eng->dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
      }
    }
    eng->log(id, TSCNS::rdtsc(), lv, std::forward<Args>(args)...);
  }

#if FMTLOG_ENABLE_COMPILE
  template <typename CompiledStr, typename... Args>
  FMTLOG_ALWAYS_INLINE static void log_macro_compiled(std::atomic<uint32_t>& site_id,
                                                       const std::source_location& loc, Level lv,
                                                       CompiledStr, Args&&... args) noexcept {
    Engine* eng = fast_instance();
    if (eng == nullptr) [[unlikely]] {
      return;
    }
    uint32_t id = site_id.load(std::memory_order_acquire);
    if (id == 0) [[unlikely]] {
      try {
        if constexpr (has_named_args<Args...>()) {
          constexpr fmt::string_view sv = static_cast<fmt::string_view>(CompiledStr());
          eng->registry_.register_site(site_id, format_to_buffer<Args...>, loc, lv,
                                       unname_format(sv, args...));
        }
        else {
          eng->registry_.register_site(site_id, format_to_buffer_compiled<CompiledStr, Args...>,
                                       loc, lv, std::string{});
        }
        id = site_id.load(std::memory_order_acquire);
      }
      catch (...) {
        eng->dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
      }
    }
    eng->log(id, TSCNS::rdtsc(), lv, std::forward<Args>(args)...);
  }
#endif

  template <typename... Args>
  void log_once(const std::source_location& loc, Level lv, fmt::format_string<Args...> fmt_str,
                Args&&... args) noexcept {
    log_once_impl(loc, lv, [&](MemoryBuffer& buf) {
      fmt::vformat_to(fmt::appender(buf), fmt_str.str, fmt::make_format_args(args...));
    });
  }

#if FMTLOG_ENABLE_COMPILE
  template <typename CompiledStr, typename... Args>
  void log_once_compiled(const std::source_location& loc, Level lv, CompiledStr,
                         Args&&... args) noexcept {
    log_once_impl(loc, lv, [&](MemoryBuffer& buf) {
      if constexpr (has_named_args<Args...>()) {
        constexpr fmt::string_view sv = static_cast<fmt::string_view>(CompiledStr());
        fmt::vformat_to(fmt::appender(buf), sv, fmt::make_format_args(args...));
      }
      else {
        CompiledFormatterFinish<CompiledStr>{}(buf, args...);
      }
    });
  }
#endif

private:
  struct HeapNode
  {
    explicit HeapNode(ThreadBuffer* buffer) : tb(buffer) {}
    ThreadBuffer* tb;
    const SPSCVarQueue::MsgHeader* header{nullptr};
    uint32_t cached_name_ver{0};
    std::string cached_name;

    void refresh_name() {
      uint32_t ver = tb->name_ver.load(std::memory_order_acquire);
      if (ver != cached_name_ver) [[unlikely]] {
        std::lock_guard<std::mutex> lk(tb->name_mutex);
        cached_name.assign(tb->name, tb->name_len);
        cached_name_ver = tb->name_ver.load(std::memory_order_relaxed);
      }
    }
  };

  static ThreadBufferOwner& tls_owner() noexcept {
    static thread_local ThreadBufferOwner owner;
    return owner;
  }

  static MemoryBuffer& tls_once_buf() noexcept {
    static thread_local MemoryBuffer buf;
    return buf;
  }

  void record_sink_errors(uint64_t errs) noexcept {
    if (errs > 0) {
      write_errors_.fetch_add(errs, std::memory_order_relaxed);
    }
  }

  FMTLOG_ALWAYS_INLINE SPSCVarQueue::MsgHeader* try_alloc_slot(std::size_t payload_sz) noexcept {
    if (payload_sz > SPSCVarQueue::max_payload_size()) [[unlikely]] {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      notify_queue_full();
      return nullptr;
    }

    auto alloc_sz = static_cast<uint32_t>(payload_sz);
    bool invoke_cb = true;
    do {
      if (auto* header = alloc_msg(alloc_sz, invoke_cb)) [[likely]] {
        return header;
      }
      invoke_cb = false;
      if constexpr (FMTLOG_BLOCK != 0) {
        if (g_destroyed.load(std::memory_order_acquire)) [[unlikely]] {
          return nullptr;
        }
        std::this_thread::yield();
      }
    } while (FMTLOG_BLOCK);

    dropped_.fetch_add(1, std::memory_order_relaxed);
    return nullptr;
  }

  template <typename FormatBodyFn>
  void log_once_impl(const std::source_location& loc, Level lv, FormatBodyFn&& fn) noexcept {
    if (g_destroyed.load(std::memory_order_relaxed)) [[unlikely]] {
      return;
    }
    int64_t tsc = TSCNS::rdtsc();
    auto& buf = tls_once_buf();
    buf.clear();
    try {
      fn(buf);
    }
    catch (...) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      return;
    }

    const char* file = loc.file_name();
    const char* func = loc.function_name();
    uint32_t line = loc.line();
    constexpr std::size_t kMetaBytes =
      sizeof(int64_t) + sizeof(const char*) + sizeof(const char*) + sizeof(uint32_t);
    std::size_t payload_sz = kMetaBytes + buf.size();

    auto* header = try_alloc_slot(payload_sz);
    if (header == nullptr) [[unlikely]] {
      return;
    }

    char* out = header->payload();
    std::memcpy(out, &tsc, sizeof(int64_t));
    out += sizeof(int64_t);
    std::memcpy(out, &file, sizeof(const char*));
    out += sizeof(const char*);
    std::memcpy(out, &func, sizeof(const char*));
    out += sizeof(const char*);
    std::memcpy(out, &line, sizeof(uint32_t));
    out += sizeof(uint32_t);
    if (buf.size() > 0) {
      std::memcpy(out, buf.data(), buf.size());
    }
    header->log_id = static_cast<uint32_t>(lv);
    header->publish(static_cast<uint32_t>(payload_sz));
  }

  FMTLOG_ALWAYS_INLINE SPSCVarQueue::MsgHeader* alloc_msg(uint32_t size,
                                                          bool invoke_qfull_cb) noexcept {
    ThreadBuffer* tb = g_tls_buffer;
    if (tb == nullptr) [[unlikely]] {
      preallocate();
      tb = g_tls_buffer;
      if (tb == nullptr) return nullptr;
    }
    auto* ret = tb->queue.alloc(size);
    if (ret == nullptr && invoke_qfull_cb) [[unlikely]] {
      notify_queue_full();
    }
    return ret;
  }

  void notify_queue_full() noexcept {
    QueueFullCallback cb = nullptr;
    void* arg = nullptr;
    {
      std::lock_guard<std::mutex> lk(qfull_cb_mutex_);
      cb = q_full_cb_;
      arg = q_full_cb_arg_;
    }
    if (cb != nullptr) cb(arg);
  }

  void drain_pending_thread_buffers() {
    if (!has_new_thread_buffers_.load(std::memory_order_acquire)) return;
    std::vector<ThreadBuffer*> pending;
    {
      std::lock_guard<std::mutex> lk(buffer_mutex_);
      has_new_thread_buffers_.store(false, std::memory_order_relaxed);
      pending.swap(thread_buffers_);
    }
    for (auto* tb : pending) {
      bg_thread_buffers_.emplace_back(tb);
    }
  }

  void release_all_buffers_locked() noexcept {
    drain_pending_thread_buffers();
    for (auto& node : bg_thread_buffers_) {
      if (node.tb != nullptr) node.tb->release_ref();
    }
    bg_thread_buffers_.clear();
  }

  void adjust_heap(std::size_t i) noexcept {
    while (true) {
      std::size_t min_i = i;
      std::size_t ch_start = i * 2 + 1;
      std::size_t end = std::min(ch_start + 2, bg_thread_buffers_.size());
      for (std::size_t ch = ch_start; ch < end; ++ch) {
        const auto* h_ch = bg_thread_buffers_[ch].header;
        const auto* h_min = bg_thread_buffers_[min_i].header;
        if (h_ch != nullptr) {
          int64_t t_ch = 0;
          std::memcpy(&t_ch, h_ch->payload(), sizeof(int64_t));
          if (h_min == nullptr) {
            min_i = ch;
          }
          else {
            int64_t t_min = 0;
            std::memcpy(&t_min, h_min->payload(), sizeof(int64_t));
            if (t_ch < t_min) min_i = ch;
          }
        }
      }
      if (min_i == i) break;
      std::swap(bg_thread_buffers_[i], bg_thread_buffers_[min_i]);
      i = min_i;
    }
  }

  void handle_log(fmt::string_view thread_name, const SPSCVarQueue::MsgHeader* header) {
    if (header->log_id == SiteRegistry::kDroppedLogId) [[unlikely]] {
      return;
    }
    const char* data = header->payload();
    const char* end = data + header->payload_size();
    int64_t tsc = 0;
    std::memcpy(&tsc, data, sizeof(int64_t));
    data += sizeof(int64_t);

    StaticLogInfo& info = registry_[header->log_id];
    fmt::string_view short_loc;
    fmt::string_view full_loc;
    std::size_t base_pos = 0;
    fmt::string_view func_name;

    if (info.format_to_fn == nullptr) {
      const char* file = nullptr;
      const char* func = nullptr;
      uint32_t line = 0;
      std::memcpy(&file, data, sizeof(const char*));
      data += sizeof(const char*);
      std::memcpy(&func, data, sizeof(const char*));
      data += sizeof(const char*);
      std::memcpy(&line, data, sizeof(uint32_t));
      data += sizeof(uint32_t);

      once_loc_buf_.clear();
      fmt::format_to(std::back_inserter(once_loc_buf_), "{}:{}", file ? file : "<unknown>", line);
      if (file != nullptr) {
        std::size_t slash = std::string_view(file).find_last_of("/\\");
        base_pos = (slash == std::string_view::npos) ? 0 : (slash + 1);
      }
      full_loc = once_loc_buf_;
      short_loc = fmt::string_view(once_loc_buf_.data() + base_pos, once_loc_buf_.size() - base_pos);
      func_name = func != nullptr ? fmt::string_view(func) : fmt::string_view("");
    }
    else {
      short_loc = info.short_location();
      full_loc = info.full_location();
      base_pos = info.base_pos;
      func_name = info.function;
    }

    int64_t ts_ns = tscns_.tsc2ns(tsc);
    date_cache_.update(ts_ns);

    if (sink_.needs_daily_rotate(date_cache_.ymd_key())) [[unlikely]] {
      uint64_t errs = 0;
      sink_.rotate_daily(date_cache_.ymd_key(), membuf_, errs);
      record_sink_errors(errs);
    }

    std::size_t header_pos = membuf_.size();
    pattern_.format(membuf_, date_cache_, info.level, short_loc, full_loc, func_name, thread_name);
    std::size_t body_pos = membuf_.size();

    if (info.format_to_fn != nullptr) {
      info.format_to_fn(info.format_string, data, membuf_);
    }
    else {
      membuf_.append(fmt::string_view(data, static_cast<std::size_t>(end - data)));
    }

    if (log_cb_ != nullptr &&
        static_cast<uint8_t>(info.level) >= static_cast<uint8_t>(min_cb_level_)) {
      log_cb_(RecordView{
                .timestamp_ns = ts_ns,
                .level = info.level,
                .location = full_loc,
                .base_pos = base_pos,
                .function = func_name,
                .thread_name = thread_name,
                .message = fmt::string_view(membuf_.data() + header_pos, membuf_.size() - header_pos),
                .body_pos = body_pos - header_pos,
                .file_pos = sink_.file_pos() + header_pos,
              },
              log_cb_user_data_);
    }

    membuf_.push_back('\n');
    logged_.fetch_add(1, std::memory_order_relaxed);

    if (sink_.needs_size_rotate(membuf_.size())) [[unlikely]] {
      uint64_t errs = 0;
      sink_.rotate_size(membuf_, errs);
      record_sink_errors(errs);
    }
    else if (membuf_.size() >= sink_.flush_buf_size ||
             static_cast<uint8_t>(info.level) >= static_cast<uint8_t>(sink_.flush_log_level)) {
      flush_sink();
    }
  }

  void flush_sink() noexcept {
    uint64_t errs = 0;
    sink_.flush(membuf_, errs);
    record_sink_errors(errs);
  }

  void poll_locked(bool force_flush) {
    tscns_.calibrate();
    registry_.drain_pending();
    drain_pending_thread_buffers();
    int64_t cutoff_tsc = TSCNS::rdtsc();

    for (std::size_t i = 0; i < bg_thread_buffers_.size(); ++i) {
      auto& node = bg_thread_buffers_[i];
      if (node.header == nullptr) {
        node.header = node.tb->queue.front();
      }
      if (node.header == nullptr && node.tb->should_deallocate.load(std::memory_order_acquire)) {
        node.header = node.tb->queue.front();
        if (node.header == nullptr) {
          node.tb->release_ref();
          node = std::move(bg_thread_buffers_.back());
          bg_thread_buffers_.pop_back();
          --i;
        }
      }
    }

    if (!bg_thread_buffers_.empty()) {
      if (bg_thread_buffers_.size() == 1) {
        auto& node = bg_thread_buffers_[0];
        const auto* h = node.header;
        if (h != nullptr) {
          node.refresh_name();
          do {
            if (h->log_id >= registry_.bg_size()) [[unlikely]] {
              registry_.drain_pending();
              if (h->log_id >= registry_.bg_size()) break;
            }
            int64_t msg_tsc = 0;
            std::memcpy(&msg_tsc, h->payload(), sizeof(int64_t));
            if (msg_tsc > cutoff_tsc) break;

            handle_log(node.cached_name, h);
            node.tb->queue.pop();
            h = node.tb->queue.front();
            node.header = h;
          } while (h != nullptr);
        }
      }
      else {
        for (std::size_t i = bg_thread_buffers_.size() / 2 + 1; i > 0; --i) {
          adjust_heap(i - 1);
        }

        const std::size_t n = bg_thread_buffers_.size();
        while (true) {
          auto& top = bg_thread_buffers_[0];
          const auto* h = top.header;
          if (h == nullptr) break;

          int64_t msg_tsc = 0;
          std::memcpy(&msg_tsc, h->payload(), sizeof(int64_t));
          if (msg_tsc > cutoff_tsc) break;

          int64_t batch_limit = cutoff_tsc;
          if (const auto* c1 = bg_thread_buffers_[1].header) {
            int64_t t1 = 0;
            std::memcpy(&t1, c1->payload(), sizeof(int64_t));
            if (t1 < batch_limit) batch_limit = t1;
          }
          if (n > 2) {
            if (const auto* c2 = bg_thread_buffers_[2].header) {
              int64_t t2 = 0;
              std::memcpy(&t2, c2->payload(), sizeof(int64_t));
              if (t2 < batch_limit) batch_limit = t2;
            }
          }

          top.refresh_name();
          do {
            if (h->log_id >= registry_.bg_size()) [[unlikely]] {
              registry_.drain_pending();
              if (h->log_id >= registry_.bg_size()) goto done_heap_drain;
            }
            handle_log(top.cached_name, h);
            top.tb->queue.pop();
            h = top.tb->queue.front();
            top.header = h;
            if (h == nullptr) break;
            std::memcpy(&msg_tsc, h->payload(), sizeof(int64_t));
          } while (msg_tsc <= batch_limit);

          adjust_heap(0);
        }
      done_heap_drain:;
      }
    }

    if (membuf_.size() == 0) return;
    if (!sink_.is_managed() || force_flush) {
      flush_sink();
      return;
    }
    int64_t now_ns = tscns_.tsc2ns(cutoff_tsc);
    if (now_ns > sink_.next_flush_time_ns_) {
      flush_sink();
    }
    else if (sink_.next_flush_time_ns_ == (std::numeric_limits<int64_t>::max)()) {
      sink_.next_flush_time_ns_ = now_ns + sink_.flush_delay_ns;
    }
  }

  void polling_loop() {
    while (true) {
      int64_t before = tscns_.rdns();
      {
        std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
        poll_locked(false);
      }
      int64_t elapsed = tscns_.rdns() - before;
      int64_t interval = poll_interval_ns_.load(std::memory_order_relaxed);

      std::unique_lock<std::mutex> sleep_lk(wake_mutex_);
      if (stop_requested_) {
        break;
      }
      if (interval <= 0) {
        sleep_lk.unlock();
        std::this_thread::yield();
      }
      else if (elapsed < interval) {
        if (wake_cv_.wait_for(sleep_lk, std::chrono::nanoseconds(interval - elapsed),
                              [this]() { return stop_requested_; })) {
          break;
        }
      }
    }
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    poll_locked(true);
  }

  TSCNS tscns_;
  DateCache date_cache_;
  HeaderPattern pattern_;
  FileSink sink_;
  MemoryBuffer membuf_;
  std::string once_loc_buf_;
  SiteRegistry registry_;

  std::atomic<int64_t> poll_interval_ns_{1'000'000};

  std::mutex buffer_mutex_;
  std::atomic<bool> has_new_thread_buffers_{false};
  std::vector<ThreadBuffer*> thread_buffers_;
  std::vector<HeapNode> bg_thread_buffers_;

  std::mutex qfull_cb_mutex_;
  QueueFullCallback q_full_cb_{nullptr};
  void* q_full_cb_arg_{nullptr};

  LogCallback log_cb_{nullptr};
  Level min_cb_level_{Level::Info};
  void* log_cb_user_data_{nullptr};

  std::atomic<uint64_t> logged_{0};
  std::atomic<uint64_t> dropped_{0};
  std::atomic<uint64_t> write_errors_{0};

  std::recursive_mutex poll_mutex_;
  std::mutex wake_mutex_;
  std::condition_variable wake_cv_;
  bool stop_requested_{false};
  std::thread polling_thread_;
};

} // namespace fmtlog::detail
