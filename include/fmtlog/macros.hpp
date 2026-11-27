#pragma once

#include "fmtlog/api.hpp"

#if FMTLOG_ENABLE_COMPILE
#  define FMTLOG_DISPATCH_MACRO(site_id, loc, level, format, ...)                                  \
    ::fmtlog::detail::Engine::log_macro_compiled(                                                  \
      (site_id), (loc), (level), FMT_COMPILE(format) __VA_OPT__(, ) __VA_ARGS__)
#  define FMTLOG_DISPATCH_ONCE(eng, loc, level, format, ...)                                       \
    (eng)->log_once_compiled((loc), (level), FMT_COMPILE(format) __VA_OPT__(, ) __VA_ARGS__)
#else
#  define FMTLOG_DISPATCH_MACRO(site_id, loc, level, format, ...)                                  \
    ::fmtlog::detail::Engine::log_macro(                                                           \
      (site_id), (loc), (level), (format) __VA_OPT__(, ) __VA_ARGS__)
#  define FMTLOG_DISPATCH_ONCE(eng, loc, level, format, ...)                                       \
    (eng)->log_once((loc), (level), (format) __VA_OPT__(, ) __VA_ARGS__)
#endif

#define FMTLOG(level, format, ...)                                                                 \
  do {                                                                                             \
    if (!::fmtlog::check_level(level)) {                                                           \
      break;                                                                                       \
    }                                                                                              \
    static ::std::atomic<::std::uint32_t> fmtlog_site_id{0};                                       \
    FMTLOG_DISPATCH_MACRO(                                                                         \
      fmtlog_site_id, ::std::source_location::current(), (level),                                  \
      (format) __VA_OPT__(, ) __VA_ARGS__);                                                        \
  } while (false)

#define FMTLOG_LIMIT(min_interval, level, format, ...)                                             \
  do {                                                                                             \
    if (!::fmtlog::check_level(level)) {                                                           \
      break;                                                                                       \
    }                                                                                              \
    auto* fmtlog_eng = ::fmtlog::detail::Engine::fast_instance();                                  \
    if (fmtlog_eng == nullptr) [[unlikely]] {                                                      \
      break;                                                                                       \
    }                                                                                              \
    static ::std::atomic<::std::uint32_t> fmtlog_site_id{0};                                       \
    static ::std::atomic<::std::int64_t> fmtlog_limit_ns{0};                                       \
    ::std::int64_t fmtlog_tsc = ::fmtlog::detail::TSCNS::rdtsc();                                  \
    ::std::int64_t fmtlog_now_ns = fmtlog_eng->tscns().tsc2ns(fmtlog_tsc);                         \
    ::std::int64_t fmtlog_next_ns = fmtlog_limit_ns.load(::std::memory_order_relaxed);             \
    if (fmtlog_now_ns < fmtlog_next_ns) {                                                          \
      break;                                                                                       \
    }                                                                                              \
    ::std::int64_t fmtlog_iv_ns = ::fmtlog::detail::to_ns(min_interval);                           \
    if (!fmtlog_limit_ns.compare_exchange_strong(fmtlog_next_ns, fmtlog_now_ns + fmtlog_iv_ns,     \
                                                 ::std::memory_order_relaxed)) {                   \
      break;                                                                                       \
    }                                                                                              \
    FMTLOG_DISPATCH_MACRO(                                                                         \
      fmtlog_site_id, ::std::source_location::current(), (level),                                  \
      (format) __VA_OPT__(, ) __VA_ARGS__);                                                        \
  } while (false)

#define FMTLOG_ONCE(level, format, ...)                                                            \
  do {                                                                                             \
    if (!::fmtlog::check_level(level)) {                                                           \
      break;                                                                                       \
    }                                                                                              \
    if (auto* fmtlog_eng = ::fmtlog::detail::Engine::fast_instance()) {                            \
      FMTLOG_DISPATCH_ONCE(fmtlog_eng, ::std::source_location::current(), (level),                 \
                           (format) __VA_OPT__(, ) __VA_ARGS__);                                   \
    }                                                                                              \
  } while (false)

#if FMTLOG_ACTIVE_LEVEL <= FMTLOG_LEVEL_DEBUG
#  define FMTLOG_DEBUG(format, ...) FMTLOG(::fmtlog::Level::Debug, format __VA_OPT__(, ) __VA_ARGS__)
#  define FMTLOG_DEBUG_ONCE(format, ...)                                                           \
    FMTLOG_ONCE(::fmtlog::Level::Debug, format __VA_OPT__(, ) __VA_ARGS__)
#  define FMTLOG_DEBUG_LIMIT(min_interval, format, ...)                                            \
    FMTLOG_LIMIT(min_interval, ::fmtlog::Level::Debug, format __VA_OPT__(, ) __VA_ARGS__)
#else
#  define FMTLOG_DEBUG(format, ...) ((void)0)
#  define FMTLOG_DEBUG_ONCE(format, ...) ((void)0)
#  define FMTLOG_DEBUG_LIMIT(min_interval, format, ...) ((void)0)
#endif

#if FMTLOG_ACTIVE_LEVEL <= FMTLOG_LEVEL_INFO
#  define FMTLOG_INFO(format, ...) FMTLOG(::fmtlog::Level::Info, format __VA_OPT__(, ) __VA_ARGS__)
#  define FMTLOG_INFO_ONCE(format, ...)                                                            \
    FMTLOG_ONCE(::fmtlog::Level::Info, format __VA_OPT__(, ) __VA_ARGS__)
#  define FMTLOG_INFO_LIMIT(min_interval, format, ...)                                             \
    FMTLOG_LIMIT(min_interval, ::fmtlog::Level::Info, format __VA_OPT__(, ) __VA_ARGS__)
#else
#  define FMTLOG_INFO(format, ...) ((void)0)
#  define FMTLOG_INFO_ONCE(format, ...) ((void)0)
#  define FMTLOG_INFO_LIMIT(min_interval, format, ...) ((void)0)
#endif

#if FMTLOG_ACTIVE_LEVEL <= FMTLOG_LEVEL_WARN
#  define FMTLOG_WARN(format, ...) FMTLOG(::fmtlog::Level::Warn, format __VA_OPT__(, ) __VA_ARGS__)
#  define FMTLOG_WARN_ONCE(format, ...)                                                            \
    FMTLOG_ONCE(::fmtlog::Level::Warn, format __VA_OPT__(, ) __VA_ARGS__)
#  define FMTLOG_WARN_LIMIT(min_interval, format, ...)                                             \
    FMTLOG_LIMIT(min_interval, ::fmtlog::Level::Warn, format __VA_OPT__(, ) __VA_ARGS__)
#else
#  define FMTLOG_WARN(format, ...) ((void)0)
#  define FMTLOG_WARN_ONCE(format, ...) ((void)0)
#  define FMTLOG_WARN_LIMIT(min_interval, format, ...) ((void)0)
#endif

#if FMTLOG_ACTIVE_LEVEL <= FMTLOG_LEVEL_ERROR
#  define FMTLOG_ERROR(format, ...) FMTLOG(::fmtlog::Level::Error, format __VA_OPT__(, ) __VA_ARGS__)
#  define FMTLOG_ERROR_ONCE(format, ...)                                                           \
    FMTLOG_ONCE(::fmtlog::Level::Error, format __VA_OPT__(, ) __VA_ARGS__)
#  define FMTLOG_ERROR_LIMIT(min_interval, format, ...)                                            \
    FMTLOG_LIMIT(min_interval, ::fmtlog::Level::Error, format __VA_OPT__(, ) __VA_ARGS__)
#else
#  define FMTLOG_ERROR(format, ...) ((void)0)
#  define FMTLOG_ERROR_ONCE(format, ...) ((void)0)
#  define FMTLOG_ERROR_LIMIT(min_interval, format, ...) ((void)0)
#endif

#ifndef FMTLOG_NO_SHORT_MACROS
#  define logd(format, ...) FMTLOG_DEBUG(format __VA_OPT__(, ) __VA_ARGS__)
#  define logdo(format, ...) FMTLOG_DEBUG_ONCE(format __VA_OPT__(, ) __VA_ARGS__)
#  define logdl(min_interval, format, ...)                                                         \
    FMTLOG_DEBUG_LIMIT(min_interval, format __VA_OPT__(, ) __VA_ARGS__)

#  define logi(format, ...) FMTLOG_INFO(format __VA_OPT__(, ) __VA_ARGS__)
#  define logio(format, ...) FMTLOG_INFO_ONCE(format __VA_OPT__(, ) __VA_ARGS__)
#  define logil(min_interval, format, ...)                                                         \
    FMTLOG_INFO_LIMIT(min_interval, format __VA_OPT__(, ) __VA_ARGS__)

#  define logw(format, ...) FMTLOG_WARN(format __VA_OPT__(, ) __VA_ARGS__)
#  define logwo(format, ...) FMTLOG_WARN_ONCE(format __VA_OPT__(, ) __VA_ARGS__)
#  define logwl(min_interval, format, ...)                                                         \
    FMTLOG_WARN_LIMIT(min_interval, format __VA_OPT__(, ) __VA_ARGS__)

#  define loge(format, ...) FMTLOG_ERROR(format __VA_OPT__(, ) __VA_ARGS__)
#  define logeo(format, ...) FMTLOG_ERROR_ONCE(format __VA_OPT__(, ) __VA_ARGS__)
#  define logel(min_interval, format, ...)                                                         \
    FMTLOG_ERROR_LIMIT(min_interval, format __VA_OPT__(, ) __VA_ARGS__)
#endif
