#pragma once

#include "fmtlog/config.hpp"
#include "fmtlog/detail/engine.hpp"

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

namespace detail {

template <typename T>
struct IsCompiledWithLoc : std::false_type {};

template <typename S>
struct IsCompiledWithLoc<CompiledWithLocation<S>> : std::true_type {};

template <typename T>
concept CompiledFormatArg =
  IsCompiledWithLoc<std::remove_cvref_t<T>>::value ||
  fmt::is_compiled_string<std::remove_cvref_t<T>>::value;

} // namespace detail
#endif

inline void init(const Config& cfg = {}) {
  if (auto* eng = detail::Engine::try_instance()) eng->apply_config(cfg);
}

inline void shutdown() noexcept {
  if (auto* eng = detail::Engine::try_instance()) eng->shutdown();
}

inline void preallocate() noexcept {
  if (auto* eng = detail::Engine::try_instance()) eng->preallocate();
}

inline void set_level(Level lv) noexcept {
  if (auto* eng = detail::Engine::try_instance()) eng->set_level(lv);
}

inline Level get_level() noexcept {
  auto* eng = detail::Engine::try_instance();
  return eng != nullptr ? eng->get_level() : Level::Off;
}

FMTLOG_ALWAYS_INLINE bool check_level(Level lv) noexcept {
  return detail::Engine::check_level_fast(lv);
}

inline void set_thread_name(const char* name) noexcept {
  if (auto* eng = detail::Engine::try_instance()) eng->set_thread_name(name);
}

inline void set_log_file(const char* filename, bool truncate = false,
                         const RotateConfig& rotate = {}) {
  if (auto* eng = detail::Engine::try_instance()) eng->set_log_file(filename, truncate, rotate);
}

inline void set_rotate(const RotateConfig& rotate) {
  if (auto* eng = detail::Engine::try_instance()) eng->set_rotate(rotate);
}

inline void set_log_file(std::FILE* fp, bool manage = false) {
  if (auto* eng = detail::Engine::try_instance()) eng->set_log_file(fp, manage);
}

inline void close_log_file() noexcept {
  if (auto* eng = detail::Engine::try_instance()) eng->close_log_file();
}

inline void set_header_pattern(const char* pattern) {
  if (auto* eng = detail::Engine::try_instance()) eng->set_header_pattern(pattern);
}

template <typename Rep, typename Period>
inline void set_flush_delay(std::chrono::duration<Rep, Period> delay) noexcept {
  if (auto* eng = detail::Engine::try_instance()) {
    eng->set_flush_delay(std::chrono::duration_cast<std::chrono::nanoseconds>(delay));
  }
}

inline void set_flush_buf_size(uint32_t bytes) noexcept {
  if (auto* eng = detail::Engine::try_instance()) eng->set_flush_buf_size(bytes);
}

inline void flush_on(Level lv) noexcept {
  if (auto* eng = detail::Engine::try_instance()) eng->flush_on(lv);
}

inline void set_callback(LogCallback cb, Level min_level = Level::Info,
                         void* user_data = nullptr) noexcept {
  if (auto* eng = detail::Engine::try_instance()) eng->set_callback(cb, min_level, user_data);
}

inline void set_queue_full_callback(QueueFullCallback cb, void* user_data = nullptr) noexcept {
  if (auto* eng = detail::Engine::try_instance()) eng->set_queue_full_callback(cb, user_data);
}

inline void poll(bool force_flush = false) {
  if (auto* eng = detail::Engine::try_instance()) eng->poll(force_flush);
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
  if (auto* eng = detail::Engine::try_instance()) eng->stop_polling();
}

inline Stats stats() noexcept {
  auto* eng = detail::Engine::try_instance();
  return eng != nullptr ? eng->stats() : Stats{};
}

template <typename... Args>
FMTLOG_ALWAYS_INLINE void log(Level lv, FormatWithLocation<std::type_identity_t<Args>...> fmt_loc,
                              Args&&... args) noexcept {
  if (!check_level(lv)) return;
  auto* eng = detail::Engine::fast_instance();
  if (eng == nullptr) [[unlikely]] {
    return;
  }
  uint32_t id = 0;
  try {
    id = detail::get_or_resolve_site_id<false, void, Args...>(
      eng->registry(), fmt_loc.loc, lv, fmt_loc.fmt.str, std::forward<Args>(args)...);
  }
  catch (...) {
    return;
  }
  eng->log(id, detail::TSCNS::rdtsc(), lv, std::forward<Args>(args)...);
}

#if FMTLOG_ENABLE_COMPILE
template <typename S, typename... Args>
FMTLOG_ALWAYS_INLINE void log(Level lv, const CompiledWithLocation<S>& fmt_loc,
                              Args&&... args) noexcept {
  if (!check_level(lv)) return;
  auto* eng = detail::Engine::fast_instance();
  if (eng == nullptr) [[unlikely]] {
    return;
  }
  uint32_t id = 0;
  try {
    constexpr fmt::string_view sv = static_cast<fmt::string_view>(S());
    id = detail::get_or_resolve_site_id<true, S, Args...>(eng->registry(), fmt_loc.loc, lv, sv,
                                                          std::forward<Args>(args)...);
  }
  catch (...) {
    return;
  }
  eng->log(id, detail::TSCNS::rdtsc(), lv, std::forward<Args>(args)...);
}

template <typename S, typename... Args>
  requires fmt::is_compiled_string<std::remove_cvref_t<S>>::value
FMTLOG_ALWAYS_INLINE void log(Level lv, const S& compiled_fmt, Args&&... args) noexcept {
  if (!check_level(lv)) return;
  static std::atomic<uint32_t> site_id{0};
  detail::Engine::log_macro_compiled(site_id, std::source_location{}, lv, compiled_fmt,
                                     std::forward<Args>(args)...);
}
#endif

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
template <detail::CompiledFormatArg Fmt, typename... Args>
FMTLOG_ALWAYS_INLINE void debug(const Fmt& fmt, Args&&... args) noexcept {
  log(Level::Debug, fmt, std::forward<Args>(args)...);
}

template <detail::CompiledFormatArg Fmt, typename... Args>
FMTLOG_ALWAYS_INLINE void info(const Fmt& fmt, Args&&... args) noexcept {
  log(Level::Info, fmt, std::forward<Args>(args)...);
}

template <detail::CompiledFormatArg Fmt, typename... Args>
FMTLOG_ALWAYS_INLINE void warn(const Fmt& fmt, Args&&... args) noexcept {
  log(Level::Warn, fmt, std::forward<Args>(args)...);
}

template <detail::CompiledFormatArg Fmt, typename... Args>
FMTLOG_ALWAYS_INLINE void error(const Fmt& fmt, Args&&... args) noexcept {
  log(Level::Error, fmt, std::forward<Args>(args)...);
}
#endif

template <typename... Args>
inline void log_once(Level lv, OnceFormatWithLocation<std::type_identity_t<Args>...> fmt_loc,
                     Args&&... args) noexcept {
  if (!check_level(lv)) return;
  if (auto* eng = detail::Engine::fast_instance()) {
    eng->log_once(fmt_loc.loc, lv, fmt_loc.fmt, std::forward<Args>(args)...);
  }
}

template <typename Rep, typename Period, typename... Args>
inline void log_limit(std::chrono::duration<Rep, Period> min_interval, Level lv,
                      FormatWithLocation<std::type_identity_t<Args>...> fmt_loc,
                      Args&&... args) noexcept {
  if (!check_level(lv)) return;
  auto* eng = detail::Engine::fast_instance();
  if (eng == nullptr) [[unlikely]] {
    return;
  }
  uint32_t id = 0;
  try {
    id = detail::get_or_resolve_site_id<false, void, Args...>(
      eng->registry(), fmt_loc.loc, lv, fmt_loc.fmt.str, std::forward<Args>(args)...);
  }
  catch (...) {
    return;
  }
  int64_t tsc = detail::TSCNS::rdtsc();
  int64_t now_ns = eng->tscns().tsc2ns(tsc);
  int64_t interval_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(min_interval).count();

  if (auto* slot = eng->registry().get_rate_limit_slot(id)) [[likely]] {
    int64_t next_allowed = slot->load(std::memory_order_relaxed);
    if (now_ns < next_allowed) return;
    if (!slot->compare_exchange_strong(next_allowed, now_ns + interval_ns,
                                       std::memory_order_relaxed)) {
      return;
    }
  }
  eng->log(id, tsc, lv, std::forward<Args>(args)...);
}

} // namespace fmtlog
