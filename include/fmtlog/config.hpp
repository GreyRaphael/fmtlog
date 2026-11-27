#pragma once

#define FMTLOG_VERSION_MAJOR 2
#define FMTLOG_VERSION_MINOR 1
#define FMTLOG_VERSION_PATCH 0
#define FMTLOG_VERSION                                                                             \
  (FMTLOG_VERSION_MAJOR * 10000 + FMTLOG_VERSION_MINOR * 100 + FMTLOG_VERSION_PATCH)

#if !defined(FMT_HEADER_ONLY) && !defined(FMTLOG_USE_COMPILED_FMT)
#  define FMT_HEADER_ONLY 1
#endif

#include <fmt/format.h>
#ifndef FMTLOG_DISABLE_COMPILE
#  include <fmt/compile.h>
#  ifndef FMTLOG_ENABLE_COMPILE
#    define FMTLOG_ENABLE_COMPILE 1
#  endif
#else
#  ifndef FMTLOG_ENABLE_COMPILE
#    define FMTLOG_ENABLE_COMPILE 0
#  endif
#endif

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>

#ifndef FMTLOG_QUEUE_SIZE
#  define FMTLOG_QUEUE_SIZE (1u << 20)
#endif

static_assert(FMTLOG_QUEUE_SIZE >= 4096, "FMTLOG_QUEUE_SIZE must be at least 4096 bytes");

#ifndef FMTLOG_BLOCK
#  define FMTLOG_BLOCK 0
#endif

#define FMTLOG_LEVEL_DEBUG 0
#define FMTLOG_LEVEL_INFO 1
#define FMTLOG_LEVEL_WARN 2
#define FMTLOG_LEVEL_ERROR 3
#define FMTLOG_LEVEL_OFF 4

#ifndef FMTLOG_ACTIVE_LEVEL
#  define FMTLOG_ACTIVE_LEVEL FMTLOG_LEVEL_DEBUG
#endif

#ifndef FMTLOG_ALWAYS_INLINE
#  if defined(__GNUC__) || defined(__clang__)
#    define FMTLOG_ALWAYS_INLINE inline __attribute__((always_inline))
#  elif defined(_MSC_VER)
#    define FMTLOG_ALWAYS_INLINE __forceinline
#  else
#    define FMTLOG_ALWAYS_INLINE inline
#  endif
#endif

namespace fmtlog {

namespace detail {
using MemoryBuffer = fmt::basic_memory_buffer<char, 10000>;
} // namespace detail

inline constexpr std::size_t kCacheLineSize = 64;

enum class Level : uint8_t
{
  Debug = 0,
  Info = 1,
  Warn = 2,
  Error = 3,
  Off = 4
};

constexpr fmt::string_view level_name(Level lv) noexcept {
  switch (lv) {
    case Level::Debug: return "DBG";
    case Level::Info: return "INF";
    case Level::Warn: return "WRN";
    case Level::Error: return "ERR";
    case Level::Off: return "OFF";
  }
  return "UNK";
}

enum class RotateMode : uint8_t
{
  None = 0,
  Size = 1,         // Rotate when active file size >= max_file_size
  Daily = 2,        // Rotate at local midnight (YYYY-MM-DD filename suffix)
  SizeAndDaily = 3, // Rotate on either date change or max_file_size
};

struct RotateConfig
{
  RotateMode mode = RotateMode::None;
  uint64_t max_file_size = 0; // Byte threshold for Size / SizeAndDaily
  uint32_t max_files = 0;     // Max archived files kept (excluding active file); 0 = unlimited
};

struct Stats
{
  uint64_t logged = 0;
  uint64_t dropped = 0;
  uint64_t write_errors = 0;
};

struct RecordView
{
  int64_t timestamp_ns{0};
  Level level{Level::Info};
  fmt::string_view location{};
  std::size_t base_pos{0};
  fmt::string_view function{};
  fmt::string_view thread_name{};
  fmt::string_view message{};
  std::size_t body_pos{0};
  std::size_t file_pos{0};
};

using LogCallback = void (*)(const RecordView& rec, void* user_data);
using QueueFullCallback = void (*)(void* user_data);

struct Config
{
  const char* filename = nullptr;
  std::FILE* file = nullptr;
  bool manage_file = false;
  bool truncate = false;
  Level level = Level::Info;
  Level flush_on = Level::Off;
  const char* header_pattern = "{HMSf} {s:<16} {l}[{t:<6}] ";
  std::chrono::nanoseconds flush_delay = std::chrono::seconds{3};
  uint32_t flush_buf_size = 8 * 1024;
  std::chrono::nanoseconds poll_interval = std::chrono::milliseconds{1};
  bool auto_start = false;
  LogCallback callback = nullptr;
  Level callback_min_level = Level::Info;
  void* callback_user_data = nullptr;
  QueueFullCallback queue_full_callback = nullptr;
  void* queue_full_user_data = nullptr;
  RotateConfig rotate{};
};

} // namespace fmtlog
