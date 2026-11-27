#pragma once

#include "fmtlog/config.hpp"
#include "fmtlog/detail/clock.hpp"
#include "fmtlog/detail/codec.hpp"
#include "fmtlog/detail/pattern.hpp"
#include "fmtlog/detail/sink.hpp"
#include "fmtlog/detail/spsc_queue.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <source_location>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <processthreadsapi.h>
#  include <windows.h>
#else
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
  using FormatToFn = const char* (*)(fmt::string_view fmt_str, const char* data, MemoryBuffer& out);

  static constexpr uint32_t kFirstDynamicLogId = 6;
  static constexpr uint32_t kDroppedLogId = 5;

  static Engine& instance() {
    static Engine inst;
    return inst;
  }

  static FMTLOG_ALWAYS_INLINE Engine* fast_instance() noexcept {
    Engine* eng = g_fast_engine.load(std::memory_order_acquire);
    if (eng != nullptr) [[likely]] {
      return eng;
    }
    return try_instance();
  }

  static Engine* try_instance() noexcept {
    if (g_destroyed.load(std::memory_order_acquire)) [[unlikely]] {
      return nullptr;
    }
    return &instance();
  }

  static bool is_destroyed() noexcept { return g_destroyed.load(std::memory_order_acquire); }

  static ThreadBuffer*& tls_buffer() noexcept { return g_tls_buffer; }

  static ThreadBufferOwner& tls_owner() noexcept {
    static thread_local ThreadBufferOwner owner;
    return owner;
  }

  Engine() {
    tscns_.init();
    g_current_level.store(Level::Info, std::memory_order_relaxed);
    std::FILE* default_fp = stdout;
    uint64_t errs = 0;
    sink_.set_file(default_fp, false, membuf_, errs);

    log_infos_.reserve(64);
    bg_log_infos_.reserve(128);
    // Slots 0..4 reserved for Level::Debug..Level::Off (used by log_once), slot 5 for dropped sentinel.
    for (uint8_t lv = 0; lv <= static_cast<uint8_t>(Level::Off); ++lv) {
      bg_log_infos_.emplace_back(nullptr, std::string{}, nullptr, 0, nullptr, static_cast<Level>(lv));
    }
    bg_log_infos_.emplace_back(nullptr, std::string{}, nullptr, 0, nullptr, Level::Off);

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
    set_callback(cfg.callback, cfg.callback_min_level);
    set_queue_full_callback(cfg.queue_full_callback, cfg.queue_full_user_data);

    uint64_t errs = 0;
    if (cfg.filename != nullptr) {
      std::FILE* fp = FileSink::open_file_checked(cfg.filename, cfg.truncate);
      sink_.set_file(fp, true, membuf_, errs);
    }
    else if (cfg.file != nullptr) {
      sink_.set_file(cfg.file, cfg.manage_file, membuf_, errs);
    }
    if (errs > 0) {
      write_errors_.fetch_add(errs, std::memory_order_relaxed);
    }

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
    if (errs > 0) {
      write_errors_.fetch_add(errs, std::memory_order_relaxed);
    }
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

  FMTLOG_ALWAYS_INLINE bool check_level(Level lv) const noexcept { return check_level_fast(lv); }

  void set_level(Level lv) noexcept { g_current_level.store(lv, std::memory_order_release); }

  Level get_level() const noexcept { return g_current_level.load(std::memory_order_acquire); }

  void preallocate() noexcept {
    if (g_destroyed.load(std::memory_order_acquire)) [[unlikely]] {
      return;
    }
    ThreadBuffer*& tb = tls_buffer();
    if (tb != nullptr) return;
    auto* new_tb = new (std::nothrow) ThreadBuffer();
    if (new_tb == nullptr) [[unlikely]] {
      return;
    }
#ifdef _WIN32
    uint32_t tid = static_cast<uint32_t>(::GetCurrentThreadId());
#else
    uint32_t tid = static_cast<uint32_t>(::syscall(SYS_gettid));
#endif
    auto res = fmt::format_to_n(new_tb->name, sizeof(new_tb->name) - 1, "{}", tid);
    new_tb->name_len = static_cast<uint8_t>(res.size);
    new_tb->name[new_tb->name_len] = '\0';

    tb = new_tb;
    tls_owner().tb = new_tb;

    std::lock_guard<std::mutex> guard(buffer_mutex_);
    thread_buffers_.push_back(new_tb);
    has_new_thread_buffers_.store(true, std::memory_order_release);
  }

  void set_thread_name(const char* name) noexcept {
    preallocate();
    ThreadBuffer* tb = tls_buffer();
    if (tb == nullptr) return;
    fmt::string_view sv = (name != nullptr) ? fmt::string_view(name) : fmt::string_view("");
    std::lock_guard<std::mutex> lk(tb->name_mutex);
    std::size_t len = std::min(sv.size(), sizeof(tb->name) - 1);
    if (len > 0) {
      std::memcpy(tb->name, sv.data(), len);
    }
    tb->name[len] = '\0';
    tb->name_len = static_cast<uint8_t>(len);
    tb->name_ver.fetch_add(1, std::memory_order_release);
  }

  void set_log_file(const char* filename, bool truncate) {
    std::FILE* fp = FileSink::open_file_checked(filename, truncate);
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    uint64_t errs = 0;
    sink_.set_file(fp, true, membuf_, errs);
    if (errs > 0) {
      write_errors_.fetch_add(errs, std::memory_order_relaxed);
    }
  }

  void set_log_file(std::FILE* fp, bool manage) {
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    uint64_t errs = 0;
    sink_.set_file(fp, manage, membuf_, errs);
    if (errs > 0) {
      write_errors_.fetch_add(errs, std::memory_order_relaxed);
    }
  }

  void close_log_file() noexcept {
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    uint64_t errs = 0;
    sink_.close(membuf_, errs);
    if (errs > 0) {
      write_errors_.fetch_add(errs, std::memory_order_relaxed);
    }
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

  void set_callback(LogCallback cb, Level min_level) noexcept {
    std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
    log_cb_ = cb;
    min_cb_level_ = min_level;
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
    polling_thread_ = std::jthread([this](std::stop_token st) { polling_loop(st); });
  }

  void stop_polling() noexcept {
    if (!polling_thread_.joinable()) return;
    polling_thread_.request_stop();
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

  template <typename... Args>
  void register_log_info(std::atomic<uint32_t>& site_id, FormatToFn fn,
                         const std::source_location& loc, Level lv, std::string unnamed_fmt) {
    std::lock_guard<std::mutex> lk(log_info_mutex_);
    if (site_id.load(std::memory_order_relaxed) != 0) return;
    uint32_t id = next_log_id_++;
    log_infos_.emplace_back(fn, std::move(unnamed_fmt), loc.file_name(), loc.line(),
                            loc.function_name(), lv);
    has_new_log_infos_.store(true, std::memory_order_release);
    site_id.store(id, std::memory_order_release);
  }

  template <typename... Args>
  uint32_t resolve_call_site_id(FormatToFn fn, const std::source_location& loc, Level lv,
                                fmt::string_view fmt_str, const Args&... args) {
    CallSiteKey key{loc.file_name(), fmt_str.data(), loc.line(), static_cast<uint8_t>(lv)};
    std::lock_guard<std::mutex> lk(log_info_mutex_);
    auto it = call_site_ids_.find(key);
    if (it != call_site_ids_.end()) {
      return it->second;
    }
    std::string unnamed = unname_format(fmt_str, args...);
    FormatToFn resolved_fn = fn;
    if constexpr (sizeof...(Args) == 0) {
      if (std::string_view(unnamed).find_first_of("{}") == std::string_view::npos) {
        resolved_fn = format_to_plain_text;
      }
    }
    uint32_t id = next_log_id_++;
    log_infos_.emplace_back(resolved_fn, std::move(unnamed), loc.file_name(), loc.line(),
                            loc.function_name(), lv);
    has_new_log_infos_.store(true, std::memory_order_release);
    call_site_ids_.emplace(key, id);
    return id;
  }

  std::atomic<int64_t>* get_rate_limit_slot(uint32_t log_id) noexcept {
    constexpr uint32_t kChunkShift = 8;
    constexpr uint32_t kChunkSize = 1u << kChunkShift;
    uint32_t chunk_idx = log_id >> kChunkShift;
    if (chunk_idx >= kMaxRateLimitChunks) [[unlikely]] {
      return nullptr;
    }
    auto* chunk = rate_limit_chunks_[chunk_idx].load(std::memory_order_acquire);
    if (chunk == nullptr) [[unlikely]] {
      std::lock_guard<std::mutex> lk(rate_limit_alloc_mutex_);
      chunk = rate_limit_chunks_[chunk_idx].load(std::memory_order_relaxed);
      if (chunk == nullptr) {
        chunk = new (std::nothrow) std::array<std::atomic<int64_t>, kChunkSize>{};
        if (chunk == nullptr) return nullptr;
        rate_limit_chunks_[chunk_idx].store(chunk, std::memory_order_release);
      }
    }
    return &(*chunk)[log_id & (kChunkSize - 1)];
  }

  template <typename... Args>
  FMTLOG_ALWAYS_INLINE void log(uint32_t log_id, int64_t tsc, Level lv, Args&&... args) noexcept {
    (void)lv;
    constexpr std::size_t kCstrCount = fmt::detail::count<(CStringArg<Args>)...>();
    std::size_t cstring_sizes[kCstrCount > 0 ? kCstrCount : 1]{};
    std::size_t arg_bytes = measure_args<0>(cstring_sizes, args...);
    std::size_t payload_sz = sizeof(int64_t) + arg_bytes;

    if (payload_sz > SPSCVarQueue::max_payload_size()) [[unlikely]] {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      notify_queue_full();
      return;
    }

    auto alloc_sz = static_cast<uint32_t>(payload_sz);
    bool invoke_cb = true;
    SPSCVarQueue::MsgHeader* header = nullptr;
    do {
      header = alloc_msg(alloc_sz, invoke_cb);
      if (header != nullptr) [[likely]] {
        char* out = header->payload();
        std::memcpy(out, &tsc, sizeof(int64_t));
        out += sizeof(int64_t);

        if constexpr (can_encode_nothrow<Args...>()) {
          encode_args<0>(cstring_sizes, out, std::forward<Args>(args)...);
          header->log_id = log_id;
          header->publish(alloc_sz);
        }
        else {
          try {
            encode_args<0>(cstring_sizes, out, std::forward<Args>(args)...);
            header->log_id = log_id;
            header->publish(alloc_sz);
          }
          catch (...) {
            // Keep SPSC ring consistent so subsequent messages are never blocked.
            header->log_id = kDroppedLogId;
            header->publish(alloc_sz);
            dropped_.fetch_add(1, std::memory_order_relaxed);
          }
        }
        return;
      }
      invoke_cb = false;
      if constexpr (FMTLOG_BLOCK != 0) {
        if (g_destroyed.load(std::memory_order_acquire)) [[unlikely]] {
          return;
        }
        std::this_thread::yield();
      }
    } while (FMTLOG_BLOCK);

    dropped_.fetch_add(1, std::memory_order_relaxed);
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
        eng->register_log_info(site_id, fn, loc, lv, std::move(unnamed));
        id = site_id.load(std::memory_order_acquire);
      }
      catch (...) {
        eng->dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
      }
    }
    int64_t tsc = TSCNS::rdtsc();
    eng->log(id, tsc, lv, std::forward<Args>(args)...);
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
          eng->register_log_info(site_id, format_to_buffer<Args...>, loc, lv,
                                 unname_format(sv, args...));
        }
        else {
          eng->register_log_info(site_id, format_to_buffer_compiled<CompiledStr, Args...>, loc, lv,
                                 std::string{});
        }
        id = site_id.load(std::memory_order_acquire);
      }
      catch (...) {
        eng->dropped_.fetch_add(1, std::memory_order_relaxed);
        return;
      }
    }
    int64_t tsc = TSCNS::rdtsc();
    eng->log(id, tsc, lv, std::forward<Args>(args)...);
  }
#endif

  template <typename... Args>
  void log_once(const std::source_location& loc, Level lv, fmt::format_string<Args...> fmt_str,
                Args&&... args) noexcept {
    if (g_destroyed.load(std::memory_order_relaxed)) [[unlikely]] {
      return;
    }
    int64_t tsc = tscns_.rdtsc();
    auto& buf = tls_once_buf();
    buf.clear();
    try {
      fmt::vformat_to(fmt::appender(buf), fmt_str.str, fmt::make_format_args(args...));
    }
    catch (...) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    push_once_record(tsc, loc, lv, fmt::string_view(buf.data(), buf.size()));
  }

#if FMTLOG_ENABLE_COMPILE
  template <typename CompiledStr, typename... Args>
  void log_once_compiled(const std::source_location& loc, Level lv, CompiledStr,
                         Args&&... args) noexcept {
    if (g_destroyed.load(std::memory_order_relaxed)) [[unlikely]] {
      return;
    }
    int64_t tsc = tscns_.rdtsc();
    auto& buf = tls_once_buf();
    buf.clear();
    try {
      if constexpr (has_named_args<Args...>()) {
        constexpr fmt::string_view sv = static_cast<fmt::string_view>(CompiledStr());
        fmt::vformat_to(fmt::appender(buf), sv, fmt::make_format_args(args...));
      }
      else {
        CompiledFormatterFinish<CompiledStr>{}(buf, args...);
      }
    }
    catch (...) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    push_once_record(tsc, loc, lv, fmt::string_view(buf.data(), buf.size()));
  }
#endif

  TSCNS& tscns() noexcept { return tscns_; }

private:
  static MemoryBuffer& tls_once_buf() noexcept {
    static thread_local MemoryBuffer buf;
    return buf;
  }

  void push_once_record(int64_t tsc, const std::source_location& loc, Level lv,
                        fmt::string_view body) noexcept {
    const char* file = loc.file_name();
    const char* func = loc.function_name();
    uint32_t line = loc.line();
    constexpr std::size_t kMetaBytes =
      sizeof(int64_t) + sizeof(const char*) + sizeof(const char*) + sizeof(uint32_t);
    std::size_t payload_sz = kMetaBytes + body.size();

    if (payload_sz > SPSCVarQueue::max_payload_size()) [[unlikely]] {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      notify_queue_full();
      return;
    }

    auto alloc_sz = static_cast<uint32_t>(payload_sz);
    bool invoke_cb = true;
    do {
      if (auto* header = alloc_msg(alloc_sz, invoke_cb)) [[likely]] {
        char* out = header->payload();
        std::memcpy(out, &tsc, sizeof(int64_t));
        out += sizeof(int64_t);
        std::memcpy(out, &file, sizeof(const char*));
        out += sizeof(const char*);
        std::memcpy(out, &func, sizeof(const char*));
        out += sizeof(const char*);
        std::memcpy(out, &line, sizeof(uint32_t));
        out += sizeof(uint32_t);
        if (body.size() > 0) {
          std::memcpy(out, body.data(), body.size());
        }
        header->log_id = static_cast<uint32_t>(lv);
        header->publish(alloc_sz);
        return;
      }
      invoke_cb = false;
      if constexpr (FMTLOG_BLOCK != 0) {
        if (g_destroyed.load(std::memory_order_acquire)) [[unlikely]] {
          return;
        }
        std::this_thread::yield();
      }
    } while (FMTLOG_BLOCK);

    dropped_.fetch_add(1, std::memory_order_relaxed);
  }

  struct StaticLogInfo
  {
    StaticLogInfo(FormatToFn fn, std::string fmt_str, const char* f, uint32_t l, const char* func_p,
                  Level lv)
      : format_to_fn(fn)
      , format_string(std::move(fmt_str))
      , file(f)
      , function(func_p != nullptr ? func_p : "")
      , line(l)
      , level(lv) {}

    void prepare_location() {
      if (location_ready || file == nullptr) return;
      fmt::format_to(std::back_inserter(location), "{}:{}", file, line);
      std::size_t slash = std::string_view(file).find_last_of("/\\");
      base_pos = (slash == std::string_view::npos) ? 0 : (slash + 1);
      location_ready = true;
    }

    fmt::string_view short_location() const noexcept {
      return fmt::string_view(location.data() + base_pos, location.size() - base_pos);
    }

    fmt::string_view full_location() const noexcept { return location; }

    FormatToFn format_to_fn{nullptr};
    std::string format_string;
    const char* file{nullptr};
    fmt::string_view function;
    uint32_t line{0};
    Level level{Level::Info};
    std::string location;
    std::size_t base_pos{0};
    bool location_ready{false};
  };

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

  struct CallSiteKey
  {
    const char* file;
    const char* fmt_ptr;
    uint32_t line;
    uint8_t level;

    bool operator==(const CallSiteKey& o) const noexcept {
      return file == o.file && fmt_ptr == o.fmt_ptr && line == o.line && level == o.level;
    }
  };

  struct CallSiteHash
  {
    std::size_t operator()(const CallSiteKey& k) const noexcept {
      auto h = reinterpret_cast<std::uintptr_t>(k.fmt_ptr) ^
               (reinterpret_cast<std::uintptr_t>(k.file) >> 3) ^
               (static_cast<std::uintptr_t>(k.line) * 0x9e3779b97f4a7c15ULL) ^
               static_cast<std::uintptr_t>(k.level);
      h ^= (h >> 16);
      return static_cast<std::size_t>(h);
    }
  };

  static constexpr uint32_t kMaxRateLimitChunks = 4096;
  using RateLimitChunk = std::array<std::atomic<int64_t>, 256>;

  FMTLOG_ALWAYS_INLINE SPSCVarQueue::MsgHeader* alloc_msg(uint32_t size,
                                                          bool invoke_qfull_cb) noexcept {
    ThreadBuffer* tb = tls_buffer();
    if (tb == nullptr) [[unlikely]] {
      preallocate();
      tb = tls_buffer();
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
    if (cb != nullptr) {
      cb(arg);
    }
  }

  void drain_pending_log_infos() {
    if (!has_new_log_infos_.load(std::memory_order_acquire)) return;
    std::vector<StaticLogInfo> pending;
    {
      std::lock_guard<std::mutex> lk(log_info_mutex_);
      has_new_log_infos_.store(false, std::memory_order_relaxed);
      pending.swap(log_infos_);
    }
    for (auto& info : pending) {
      info.prepare_location();
      bg_log_infos_.push_back(std::move(info));
    }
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
      if (node.tb != nullptr) {
        node.tb->release_ref();
      }
    }
    bg_thread_buffers_.clear();
    for (uint32_t i = 0; i < kMaxRateLimitChunks; ++i) {
      auto* chunk = rate_limit_chunks_[i].exchange(nullptr, std::memory_order_relaxed);
      delete chunk;
    }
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
    if (header->log_id == kDroppedLogId) [[unlikely]] {
      return;
    }
    const char* data = header->payload();
    const char* end = data + header->payload_size();
    int64_t tsc = 0;
    std::memcpy(&tsc, data, sizeof(int64_t));
    data += sizeof(int64_t);

    StaticLogInfo& info = bg_log_infos_[header->log_id];
    fmt::string_view short_loc;
    fmt::string_view full_loc;
    std::size_t base_pos = 0;
    fmt::string_view func_name;

    if (info.format_to_fn == nullptr) {
      // log_once record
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
      RecordView rec{
        .timestamp_ns = ts_ns,
        .level = info.level,
        .location = full_loc,
        .base_pos = base_pos,
        .function = func_name,
        .thread_name = thread_name,
        .message = fmt::string_view(membuf_.data() + header_pos, membuf_.size() - header_pos),
        .body_pos = body_pos - header_pos,
        .file_pos = sink_.file_pos() + header_pos,
      };
      log_cb_(rec);
    }

    membuf_.push_back('\n');
    logged_.fetch_add(1, std::memory_order_relaxed);

    if (membuf_.size() >= sink_.flush_buf_size ||
        static_cast<uint8_t>(info.level) >= static_cast<uint8_t>(sink_.flush_log_level)) {
      flush_sink();
    }
  }

  void flush_sink() noexcept {
    uint64_t errs = 0;
    sink_.flush(membuf_, errs);
    if (errs > 0) {
      write_errors_.fetch_add(errs, std::memory_order_relaxed);
    }
  }

  void poll_locked(bool force_flush) {
    tscns_.calibrate();
    drain_pending_log_infos();
    drain_pending_thread_buffers();
    int64_t cutoff_tsc = tscns_.rdtsc();

    for (std::size_t i = 0; i < bg_thread_buffers_.size(); ++i) {
      auto& node = bg_thread_buffers_[i];
      if (node.header == nullptr) {
        node.header = node.tb->queue.front();
      }
      if (node.header == nullptr && node.tb->should_deallocate.load(std::memory_order_acquire)) {
        // Re-check front() after observing should_deallocate with acquire semantics
        // so no final message emitted right before thread exit is ever missed.
        node.header = node.tb->queue.front();
        if (node.header == nullptr) {
          node.tb->release_ref();
          node = std::move(bg_thread_buffers_.back());
          bg_thread_buffers_.pop_back();
          --i;
        }
      }
    }

    if (bg_thread_buffers_.empty()) return;

    if (bg_thread_buffers_.size() == 1) {
      auto& node = bg_thread_buffers_[0];
      const auto* h = node.header;
      if (h != nullptr) {
        node.refresh_name();
        do {
          if (h->log_id >= bg_log_infos_.size()) [[unlikely]] {
            drain_pending_log_infos();
            if (h->log_id >= bg_log_infos_.size()) break;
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
          if (h->log_id >= bg_log_infos_.size()) [[unlikely]] {
            drain_pending_log_infos();
            if (h->log_id >= bg_log_infos_.size()) goto done_heap_drain;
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

  void polling_loop(std::stop_token st) {
    while (!st.stop_requested()) {
      int64_t before = tscns_.rdns();
      {
        std::lock_guard<std::recursive_mutex> lk(poll_mutex_);
        poll_locked(false);
      }
      int64_t elapsed = tscns_.rdns() - before;
      int64_t interval = poll_interval_ns_.load(std::memory_order_relaxed);
      if (interval <= 0) {
        std::this_thread::yield();
      }
      else if (elapsed < interval) {
        std::unique_lock<std::mutex> sleep_lk(wake_mutex_);
        wake_cv_.wait_for(sleep_lk, st, std::chrono::nanoseconds(interval - elapsed),
                          [] { return false; });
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

  std::atomic<int64_t> poll_interval_ns_{1'000'000};

  std::mutex log_info_mutex_;
  std::atomic<bool> has_new_log_infos_{false};
  uint32_t next_log_id_{kFirstDynamicLogId};
  std::vector<StaticLogInfo> log_infos_;
  std::vector<StaticLogInfo> bg_log_infos_;
  std::unordered_map<CallSiteKey, uint32_t, CallSiteHash> call_site_ids_;

  std::mutex buffer_mutex_;
  std::atomic<bool> has_new_thread_buffers_{false};
  std::vector<ThreadBuffer*> thread_buffers_;
  std::vector<HeapNode> bg_thread_buffers_;

  std::mutex rate_limit_alloc_mutex_;
  std::array<std::atomic<RateLimitChunk*>, kMaxRateLimitChunks> rate_limit_chunks_{};

  std::mutex qfull_cb_mutex_;
  QueueFullCallback q_full_cb_{nullptr};
  void* q_full_cb_arg_{nullptr};

  LogCallback log_cb_{nullptr};
  Level min_cb_level_{Level::Info};

  std::atomic<uint64_t> logged_{0};
  std::atomic<uint64_t> dropped_{0};
  std::atomic<uint64_t> write_errors_{0};

  std::recursive_mutex poll_mutex_;
  std::mutex wake_mutex_;
  std::condition_variable_any wake_cv_;
  std::jthread polling_thread_;
};

} // namespace fmtlog::detail
