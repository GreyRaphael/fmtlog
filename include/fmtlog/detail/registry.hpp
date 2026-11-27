#pragma once

#include "fmtlog/config.hpp"
#include "fmtlog/detail/codec.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <mutex>
#include <new>
#include <source_location>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fmtlog::detail {

using FormatToFn = const char* (*)(fmt::string_view fmt_str, const char* data, MemoryBuffer& out);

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

struct TlsCallSiteSlot
{
  const char* file{nullptr};
  const char* fmt_ptr{nullptr};
  uint32_t line{0};
  uint32_t log_id{0};
  uint8_t level{0};
};

inline constexpr std::size_t kTlsCallSiteCacheSize = 512;
inline constinit thread_local std::array<TlsCallSiteSlot, kTlsCallSiteCacheSize>
  g_tls_call_site_cache{};

class SiteRegistry
{
public:
  static constexpr uint32_t kDroppedLogId = 5;
  static constexpr uint32_t kFirstDynamicLogId = 6;
  static constexpr uint32_t kMaxRateLimitChunks = 4096;

  SiteRegistry() {
    pending_.reserve(64);
    bg_infos_.reserve(128);
    // Slots 0..4 reserved for log_once (Level::Debug..Off), slot 5 for dropped sentinel.
    for (uint8_t lv = 0; lv <= static_cast<uint8_t>(Level::Off); ++lv) {
      bg_infos_.emplace_back(nullptr, std::string{}, nullptr, 0, nullptr, static_cast<Level>(lv));
    }
    bg_infos_.emplace_back(nullptr, std::string{}, nullptr, 0, nullptr, Level::Off);
  }

  ~SiteRegistry() { release_rate_limits(); }

  SiteRegistry(const SiteRegistry&) = delete;
  SiteRegistry& operator=(const SiteRegistry&) = delete;

  void register_site(std::atomic<uint32_t>& site_id, FormatToFn fn,
                     const std::source_location& loc, Level lv, std::string unnamed_fmt) {
    std::lock_guard<std::mutex> lk(mutex_);
    if (site_id.load(std::memory_order_relaxed) != 0) return;
    uint32_t id = next_log_id_++;
    pending_.emplace_back(fn, std::move(unnamed_fmt), loc.file_name(), loc.line(),
                          loc.function_name(), lv);
    has_pending_.store(true, std::memory_order_release);
    site_id.store(id, std::memory_order_release);
  }

  template <bool IsCompiled, typename CompiledOrVoid, typename... Args>
  uint32_t resolve_call_site(const std::source_location& loc, Level lv, fmt::string_view fmt_str,
                             const Args&... args) {
    CallSiteKey key{loc.file_name(), fmt_str.data(), loc.line(), static_cast<uint8_t>(lv)};
    std::lock_guard<std::mutex> lk(mutex_);
    if (auto it = call_site_ids_.find(key); it != call_site_ids_.end()) {
      return it->second;
    }

    FormatToFn fn = nullptr;
    std::string unnamed;
#if FMTLOG_ENABLE_COMPILE
    if constexpr (IsCompiled && !has_named_args<Args...>()) {
      fn = format_to_buffer_compiled<CompiledOrVoid, Args...>;
    }
    else
#endif
    {
      unnamed = unname_format(fmt_str, args...);
      fn = format_to_buffer<Args...>;
      if constexpr (sizeof...(Args) == 0) {
        if (std::string_view(unnamed).find_first_of("{}") == std::string_view::npos) {
          fn = format_to_plain_text;
        }
      }
    }

    uint32_t id = next_log_id_++;
    pending_.emplace_back(fn, std::move(unnamed), loc.file_name(), loc.line(), loc.function_name(),
                          lv);
    has_pending_.store(true, std::memory_order_release);
    call_site_ids_.emplace(key, id);
    return id;
  }

  void drain_pending() {
    if (!has_pending_.load(std::memory_order_acquire)) return;
    std::vector<StaticLogInfo> batch;
    {
      std::lock_guard<std::mutex> lk(mutex_);
      has_pending_.store(false, std::memory_order_relaxed);
      batch.swap(pending_);
    }
    for (auto& info : batch) {
      info.prepare_location();
      bg_infos_.push_back(std::move(info));
    }
  }

  StaticLogInfo& operator[](std::size_t idx) noexcept { return bg_infos_[idx]; }
  std::size_t bg_size() const noexcept { return bg_infos_.size(); }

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
        chunk = new (std::nothrow) RateLimitChunk{};
        if (chunk == nullptr) return nullptr;
        rate_limit_chunks_[chunk_idx].store(chunk, std::memory_order_release);
      }
    }
    return &(*chunk)[log_id & (kChunkSize - 1)];
  }

  void release_rate_limits() noexcept {
    for (uint32_t i = 0; i < kMaxRateLimitChunks; ++i) {
      delete rate_limit_chunks_[i].exchange(nullptr, std::memory_order_relaxed);
    }
  }

private:
  using RateLimitChunk = std::array<std::atomic<int64_t>, 256>;

  std::mutex mutex_;
  std::atomic<bool> has_pending_{false};
  uint32_t next_log_id_{kFirstDynamicLogId};
  std::vector<StaticLogInfo> pending_;
  std::vector<StaticLogInfo> bg_infos_;
  std::unordered_map<CallSiteKey, uint32_t, CallSiteHash> call_site_ids_;

  std::mutex rate_limit_alloc_mutex_;
  std::array<std::atomic<RateLimitChunk*>, kMaxRateLimitChunks> rate_limit_chunks_{};
};

template <bool IsCompiled, typename CompiledOrVoid, typename... Args>
FMTLOG_ALWAYS_INLINE uint32_t get_or_resolve_site_id(SiteRegistry& reg,
                                                    const std::source_location& loc, Level lv,
                                                    fmt::string_view fmt_str,
                                                    const Args&... args) {
  const char* file = loc.file_name();
  const char* fmt_ptr = fmt_str.data();
  uint32_t line = loc.line();
  auto lv_u8 = static_cast<uint8_t>(lv);

  auto h = reinterpret_cast<std::uintptr_t>(fmt_ptr) ^
           (reinterpret_cast<std::uintptr_t>(file) >> 3) ^
           (static_cast<std::uintptr_t>(line) * 0x9e3779b97f4a7c15ULL) ^
           static_cast<std::uintptr_t>(lv_u8);
  h ^= (h >> 16);
  auto& slot = g_tls_call_site_cache[h & (kTlsCallSiteCacheSize - 1)];
  if (slot.file == file && slot.line == line && slot.fmt_ptr == fmt_ptr && slot.level == lv_u8 &&
      slot.log_id != 0) [[likely]] {
    return slot.log_id;
  }

  uint32_t id = reg.resolve_call_site<IsCompiled, CompiledOrVoid, Args...>(loc, lv, fmt_str, args...);
  slot = TlsCallSiteSlot{file, fmt_ptr, line, id, lv_u8};
  return id;
}

} // namespace fmtlog::detail
