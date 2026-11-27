#pragma once

#include "fmtlog/config.hpp"
#include "fmtlog/detail/engine.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <concepts>
#include <cstdint>
#include <cstdio>
#include <source_location>
#include <type_traits>
#include <utility>

namespace fmtlog {

template <typename... Args>
struct FormatWithLocation
{
  fmt::format_string<detail::FormatArgType<Args>...> fmt;
  std::source_location loc;

  template <typename S>
    requires std::convertible_to<const S&, fmt::string_view>
  consteval FormatWithLocation(const S& s,
                               std::source_location l = std::source_location::current())
    : fmt(s), loc(l) {}
};

template <typename... Args>
struct OnceFormatWithLocation
{
  fmt::format_string<Args...> fmt;
  std::source_location loc;

  template <typename S>
    requires std::convertible_to<const S&, fmt::string_view>
  consteval OnceFormatWithLocation(const S& s,
                                   std::source_location l = std::source_location::current())
    : fmt(s), loc(l) {}
};

#if FMTLOG_ENABLE_COMPILE
template <typename S>
  requires fmt::is_compiled_string<std::remove_cvref_t<S>>::value
struct CompiledWithLocation
{
  using StringType = std::remove_cvref_t<S>;
  std::source_location loc;

  consteval CompiledWithLocation(const S&,
                                 std::source_location l = std::source_location::current()) noexcept
    : loc(l) {}
};

template <typename S>
  requires fmt::is_compiled_string<std::remove_cvref_t<S>>::value
consteval CompiledWithLocation<std::remove_cvref_t<S>> compile(
  const S& s, std::source_location l = std::source_location::current()) noexcept {
  return CompiledWithLocation<std::remove_cvref_t<S>>(s, l);
}
#endif

inline void init(const Config& cfg = {}) {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->apply_config(cfg);
  }
}

inline void shutdown() noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->shutdown();
  }
}

inline void preallocate() noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->preallocate();
  }
}

inline void set_level(Level lv) noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->set_level(lv);
  }
}

inline Level get_level() noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    return eng->get_level();
  }
  return Level::Off;
}

FMTLOG_ALWAYS_INLINE bool check_level(Level lv) noexcept {
  return detail::Engine::check_level_fast(lv);
}

inline void set_thread_name(const char* name) noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->set_thread_name(name);
  }
}

inline void set_log_file(const char* filename, bool truncate = false) {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->set_log_file(filename, truncate);
  }
}

inline void set_log_file(std::FILE* fp, bool manage = false) {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->set_log_file(fp, manage);
  }
}

inline void close_log_file() noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->close_log_file();
  }
}

inline void set_header_pattern(const char* pattern) {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->set_header_pattern(pattern);
  }
}

template <typename Rep, typename Period>
inline void set_flush_delay(std::chrono::duration<Rep, Period> delay) noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->set_flush_delay(std::chrono::duration_cast<std::chrono::nanoseconds>(delay));
  }
}

inline void set_flush_buf_size(uint32_t bytes) noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->set_flush_buf_size(bytes);
  }
}

inline void flush_on(Level lv) noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->flush_on(lv);
  }
}

inline void set_callback(LogCallback cb, Level min_level = Level::Info) noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->set_callback(cb, min_level);
  }
}

inline void set_queue_full_callback(QueueFullCallback cb, void* user_data = nullptr) noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->set_queue_full_callback(cb, user_data);
  }
}

inline void poll(bool force_flush = false) {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->poll(force_flush);
  }
}

inline void flush() { poll(true); }

template <typename Rep = int64_t, typename Period = std::milli>
inline void start_polling(
  std::chrono::duration<Rep, Period> interval = std::chrono::milliseconds{1}) noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->start_polling(std::chrono::duration_cast<std::chrono::nanoseconds>(interval));
  }
}

inline void stop_polling() noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->stop_polling();
  }
}

inline Stats stats() noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    return eng->stats();
  }
  return Stats{};
}

namespace detail {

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

template <typename... Args>
FMTLOG_ALWAYS_INLINE uint32_t get_or_resolve_site_id(Engine& eng, const std::source_location& loc,
                                                    Level lv, fmt::string_view fmt_str,
                                                    Args&&... args) {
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

  uint32_t id = eng.resolve_call_site_id(format_to_buffer<Args...>, loc, lv, fmt_str, args...);
  slot = TlsCallSiteSlot{file, fmt_ptr, line, id, lv_u8};
  return id;
}

#if FMTLOG_ENABLE_COMPILE
template <typename CompiledStr, typename... Args>
FMTLOG_ALWAYS_INLINE uint32_t get_or_resolve_compiled_site_id(Engine& eng,
                                                             const std::source_location& loc,
                                                             Level lv, const Args&... args) {
  const char* file = loc.file_name();
  constexpr fmt::string_view sv = static_cast<fmt::string_view>(CompiledStr());
  const char* fmt_ptr = sv.data();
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

  uint32_t id = 0;
  if constexpr (has_named_args<Args...>()) {
    id = eng.resolve_call_site_id(format_to_buffer<Args...>, loc, lv, sv, args...);
  }
  else {
    id = eng.resolve_call_site_id(format_to_buffer_compiled<CompiledStr, Args...>, loc, lv, sv,
                                  args...);
  }
  slot = TlsCallSiteSlot{file, fmt_ptr, line, id, lv_u8};
  return id;
}
#endif

} // namespace detail

template <typename... Args>
FMTLOG_ALWAYS_INLINE void log(Level lv, FormatWithLocation<std::type_identity_t<Args>...> fmt_loc,
                              Args&&... args) noexcept {
  if (!check_level(lv)) {
    return;
  }
  auto* eng = detail::Engine::fast_instance();
  if (eng == nullptr) [[unlikely]] {
    return;
  }
  uint32_t id = 0;
  try {
    id = detail::get_or_resolve_site_id<Args...>(*eng, fmt_loc.loc, lv, fmt_loc.fmt.str,
                                                 std::forward<Args>(args)...);
  }
  catch (...) {
    return;
  }
  int64_t tsc = eng->tscns().rdtsc();
  eng->log(id, tsc, lv, std::forward<Args>(args)...);
}

template <typename... Args>
FMTLOG_ALWAYS_INLINE void debug(FormatWithLocation<std::type_identity_t<Args>...> fmt_loc,
                                Args&&... args) noexcept {
  log(Level::Debug, fmt_loc, std::forward<Args>(args)...);
}

template <typename... Args>
FMTLOG_ALWAYS_INLINE void info(FormatWithLocation<std::type_identity_t<Args>...> fmt_loc,
                               Args&&... args) noexcept {
  log(Level::Info, fmt_loc, std::forward<Args>(args)...);
}

template <typename... Args>
FMTLOG_ALWAYS_INLINE void warn(FormatWithLocation<std::type_identity_t<Args>...> fmt_loc,
                               Args&&... args) noexcept {
  log(Level::Warn, fmt_loc, std::forward<Args>(args)...);
}

template <typename... Args>
FMTLOG_ALWAYS_INLINE void error(FormatWithLocation<std::type_identity_t<Args>...> fmt_loc,
                                Args&&... args) noexcept {
  log(Level::Error, fmt_loc, std::forward<Args>(args)...);
}

#if FMTLOG_ENABLE_COMPILE
template <typename S, typename... Args>
FMTLOG_ALWAYS_INLINE void log(Level lv, CompiledWithLocation<S> fmt_loc, Args&&... args) noexcept {
  if (!check_level(lv)) {
    return;
  }
  auto* eng = detail::Engine::fast_instance();
  if (eng == nullptr) [[unlikely]] {
    return;
  }
  uint32_t id = 0;
  try {
    id = detail::get_or_resolve_compiled_site_id<S, Args...>(*eng, fmt_loc.loc, lv, args...);
  }
  catch (...) {
    return;
  }
  int64_t tsc = detail::TSCNS::rdtsc();
  eng->log(id, tsc, lv, std::forward<Args>(args)...);
}

template <typename S, typename... Args>
  requires fmt::is_compiled_string<std::remove_cvref_t<S>>::value
FMTLOG_ALWAYS_INLINE void log(Level lv, const S& compiled_fmt, Args&&... args) noexcept {
  if (!check_level(lv)) {
    return;
  }
  static std::atomic<uint32_t> site_id{0};
  detail::Engine::log_macro_compiled(site_id, std::source_location{}, lv, compiled_fmt,
                                     std::forward<Args>(args)...);
}

template <typename S, typename... Args>
FMTLOG_ALWAYS_INLINE void debug(CompiledWithLocation<S> fmt_loc, Args&&... args) noexcept {
  log(Level::Debug, fmt_loc, std::forward<Args>(args)...);
}

template <typename S, typename... Args>
FMTLOG_ALWAYS_INLINE void info(CompiledWithLocation<S> fmt_loc, Args&&... args) noexcept {
  log(Level::Info, fmt_loc, std::forward<Args>(args)...);
}

template <typename S, typename... Args>
FMTLOG_ALWAYS_INLINE void warn(CompiledWithLocation<S> fmt_loc, Args&&... args) noexcept {
  log(Level::Warn, fmt_loc, std::forward<Args>(args)...);
}

template <typename S, typename... Args>
FMTLOG_ALWAYS_INLINE void error(CompiledWithLocation<S> fmt_loc, Args&&... args) noexcept {
  log(Level::Error, fmt_loc, std::forward<Args>(args)...);
}

template <typename S, typename... Args>
  requires fmt::is_compiled_string<std::remove_cvref_t<S>>::value
FMTLOG_ALWAYS_INLINE void debug(const S& compiled_fmt, Args&&... args) noexcept {
  log(Level::Debug, compiled_fmt, std::forward<Args>(args)...);
}

template <typename S, typename... Args>
  requires fmt::is_compiled_string<std::remove_cvref_t<S>>::value
FMTLOG_ALWAYS_INLINE void info(const S& compiled_fmt, Args&&... args) noexcept {
  log(Level::Info, compiled_fmt, std::forward<Args>(args)...);
}

template <typename S, typename... Args>
  requires fmt::is_compiled_string<std::remove_cvref_t<S>>::value
FMTLOG_ALWAYS_INLINE void warn(const S& compiled_fmt, Args&&... args) noexcept {
  log(Level::Warn, compiled_fmt, std::forward<Args>(args)...);
}

template <typename S, typename... Args>
  requires fmt::is_compiled_string<std::remove_cvref_t<S>>::value
FMTLOG_ALWAYS_INLINE void error(const S& compiled_fmt, Args&&... args) noexcept {
  log(Level::Error, compiled_fmt, std::forward<Args>(args)...);
}
#endif

template <typename... Args>
inline void log_once(Level lv, OnceFormatWithLocation<std::type_identity_t<Args>...> fmt_loc,
                     Args&&... args) noexcept {
  if (!check_level(lv)) {
    return;
  }
  auto* eng = detail::Engine::fast_instance();
  if (eng == nullptr) [[unlikely]] {
    return;
  }
  eng->log_once(fmt_loc.loc, lv, fmt_loc.fmt, std::forward<Args>(args)...);
}

template <typename Rep, typename Period, typename... Args>
inline void log_limit(std::chrono::duration<Rep, Period> min_interval, Level lv,
                      FormatWithLocation<std::type_identity_t<Args>...> fmt_loc,
                      Args&&... args) noexcept {
  if (!check_level(lv)) {
    return;
  }
  auto* eng = detail::Engine::fast_instance();
  if (eng == nullptr) [[unlikely]] {
    return;
  }
  uint32_t id = 0;
  try {
    id = detail::get_or_resolve_site_id<Args...>(*eng, fmt_loc.loc, lv, fmt_loc.fmt.str,
                                                 std::forward<Args>(args)...);
  }
  catch (...) {
    return;
  }
  int64_t tsc = eng->tscns().rdtsc();
  int64_t now_ns = eng->tscns().tsc2ns(tsc);
  int64_t interval_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(min_interval).count();

  if (auto* slot = eng->get_rate_limit_slot(id)) [[likely]] {
    int64_t next_allowed = slot->load(std::memory_order_relaxed);
    if (now_ns < next_allowed) {
      return;
    }
    if (!slot->compare_exchange_strong(next_allowed, now_ns + interval_ns,
                                       std::memory_order_relaxed)) {
      return;
    }
  }
  eng->log(id, tsc, lv, std::forward<Args>(args)...);
}

} // namespace fmtlog
