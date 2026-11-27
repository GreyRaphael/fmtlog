#define FMTLOG_NO_SHORT_MACROS
#define FMTLOG_ACTIVE_LEVEL FMTLOG_LEVEL_WARN
#include "fmtlog/fmtlog.hpp"

#include <cstdio>
#include <cstdlib>

#define CHECK(expr)                                                                                \
  do {                                                                                             \
    if (!(expr)) {                                                                                 \
      std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", #expr, __FILE__, __LINE__);               \
      std::abort();                                                                                \
    }                                                                                              \
  } while (false)

int main() {
  // Verify short macro names do NOT collide with user identifiers when FMTLOG_NO_SHORT_MACROS is set.
  int logd = 1;
  int logi = 2;
  int logw = 3;
  int loge = 4;
  CHECK(logd + logi + logw + loge == 10);

  // Compile-time active level filtering (FMTLOG_ACTIVE_LEVEL == WARN)
  FMTLOG_DEBUG("filtered out {}", logd);
  FMTLOG_INFO("filtered out {}", logi);

  fmtlog::init({.level = fmtlog::Level::Debug});
  fmtlog::close_log_file();

  FMTLOG_WARN("kept warn {}", logw);
  FMTLOG_ERROR("kept error {}", loge);
  fmtlog::flush();

  auto st = fmtlog::stats();
  CHECK(st.logged == 2);
  CHECK(st.dropped == 0);

  std::printf("no_short_macros_test passed\n");
  return 0;
}
