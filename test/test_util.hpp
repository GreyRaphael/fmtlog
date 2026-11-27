#pragma once

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#define CHECK(expr)                                                                                \
  do {                                                                                             \
    if (!(expr)) {                                                                                 \
      std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", #expr, __FILE__, __LINE__);               \
      std::abort();                                                                                \
    }                                                                                              \
  } while (false)

inline std::string fmtlog_temp_path(const char* name) {
  std::error_code ec;
  auto dir = std::filesystem::temp_directory_path(ec);
  if (ec || dir.empty()) {
    return name;
  }
  return (dir / name).string();
}
