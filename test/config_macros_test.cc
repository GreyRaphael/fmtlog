#define FMTLOG_BLOCK 1
#define FMTLOG_QUEUE_SIZE 4096
#define FMTLOG_NO_SHORT_MACROS
#define FMTLOG_ACTIVE_LEVEL FMTLOG_LEVEL_WARN
#include "fmtlog/fmtlog.hpp"
#include "test_util.hpp"

#include <atomic>
#include <cstdio>
#include <string>

static std::atomic<int> g_qfull_calls{0};

static void on_qfull(void* user_data) {
  auto* flag = static_cast<int*>(user_data);
  if (flag != nullptr) {
    *flag = 777;
  }
  g_qfull_calls.fetch_add(1, std::memory_order_relaxed);
}

int main() {
  // 1. FMTLOG_NO_SHORT_MACROS: short names must not collide with local identifiers
  int logd = 1;
  int logi = 2;
  int logw = 3;
  int loge = 4;
  CHECK(logd + logi + logw + loge == 10);

  // 2. FMTLOG_ACTIVE_LEVEL == WARN: DEBUG/INFO macros compile out
  FMTLOG_DEBUG("filtered out {}", logd);
  FMTLOG_INFO("filtered out {}", logi);

  int marker = 0;
  fmtlog::init({
    .level = fmtlog::Level::Debug,
    .queue_full_callback = on_qfull,
    .queue_full_user_data = &marker,
  });
  fmtlog::close_log_file();

  // 3. FMTLOG_BLOCK=1 + FMTLOG_QUEUE_SIZE=4096: oversize messages must drop safely without hanging
  std::string huge(5000, 'A');
  fmtlog::warn("oversize={}", huge);
  FMTLOG_ONCE(fmtlog::Level::Error, "oversize_once={}", huge);

  auto st = fmtlog::stats();
  CHECK(st.dropped == 2);
  CHECK(g_qfull_calls.load(std::memory_order_relaxed) == 2);
  CHECK(marker == 777);

  // 4. Active Warn/Error macros still log cleanly afterwards
  FMTLOG_WARN("kept warn {}", logw);
  FMTLOG_ERROR("kept error {}", loge);
  fmtlog::flush();

  st = fmtlog::stats();
  CHECK(st.logged == 2);
  CHECK(st.dropped == 2);

  fmtlog::shutdown();
  std::printf("config_macros_test passed\n");
  return 0;
}
