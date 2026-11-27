#define FMTLOG_BLOCK 1
#define FMTLOG_QUEUE_SIZE 4096
#include "fmtlog/fmtlog.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>

#define CHECK(expr)                                                                                \
  do {                                                                                             \
    if (!(expr)) {                                                                                 \
      std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", #expr, __FILE__, __LINE__);               \
      std::abort();                                                                                \
    }                                                                                              \
  } while (false)

static std::atomic<int> g_qfull_calls{0};

static void on_qfull(void* user_data) {
  auto* flag = static_cast<int*>(user_data);
  if (flag != nullptr) {
    *flag = 777;
  }
  g_qfull_calls.fetch_add(1, std::memory_order_relaxed);
}

int main() {
  int marker = 0;
  fmtlog::init({
    .level = fmtlog::Level::Info,
    .queue_full_callback = on_qfull,
    .queue_full_user_data = &marker,
  });
  fmtlog::close_log_file();

  // Message > 4096 bytes under FMTLOG_BLOCK=1 MUST NOT hang; must drop safely and notify once.
  std::string huge(5000, 'A');
  fmtlog::info("oversize={}", huge);
  FMTLOG_ONCE(fmtlog::Level::Info, "oversize_once={}", huge);

  auto st = fmtlog::stats();
  CHECK(st.dropped == 2);
  CHECK(g_qfull_calls.load(std::memory_order_relaxed) == 2);
  CHECK(marker == 777);

  // Normal message still succeeds afterwards
  fmtlog::info("normal small msg");
  fmtlog::flush();
  st = fmtlog::stats();
  CHECK(st.logged == 1);
  CHECK(st.dropped == 2);

  std::printf("block_oversize_test passed\n");
  return 0;
}
