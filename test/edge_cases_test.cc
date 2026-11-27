#include "fmtlog/fmtlog.hpp"
#include "odr_helper.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#define CHECK(expr)                                                                                \
  do {                                                                                             \
    if (!(expr)) {                                                                                 \
      std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", #expr, __FILE__, __LINE__);               \
      std::abort();                                                                                \
    }                                                                                              \
  } while (false)

static std::atomic<uint64_t> g_cb_count{0};
static void counting_cb(const fmtlog::RecordView&) {
  g_cb_count.fetch_add(1, std::memory_order_relaxed);
}

static void test_odr_multi_tu() {
  g_cb_count.store(0, std::memory_order_relaxed);
  fmtlog::init({
    .level = fmtlog::Level::Info,
    .callback = counting_cb,
    .callback_min_level = fmtlog::Level::Info,
  });
  fmtlog::close_log_file();
  auto before = fmtlog::stats();
  odr_helper_log(10);
  fmtlog::info("main tu");
  fmtlog::flush();
  auto after = fmtlog::stats();
  CHECK(after.logged - before.logged == 3);
  CHECK(g_cb_count.load(std::memory_order_relaxed) == 3);
}

static void test_qfull_null_callback() {
  fmtlog::set_callback(nullptr);
  fmtlog::set_queue_full_callback(nullptr, nullptr);
  fmtlog::close_log_file();
  auto before = fmtlog::stats();

  // Default 1MB queue: 2000 messages * 1000 bytes > 1MB, overflows without crashing.
  std::string big(1000, 'X');
  for (int i = 0; i < 2000; ++i) {
    fmtlog::info("overflow {}", big);
  }
  fmtlog::flush();
  auto after = fmtlog::stats();
  CHECK(after.dropped > before.dropped);
}

static void test_thread_churn_and_dynamic_reconfig() {
  using namespace std::chrono_literals;
  const char* f1 = "/tmp/fmtlog_edge_1.log";
  const char* f2 = "/tmp/fmtlog_edge_2.log";
  std::remove(f1);
  std::remove(f2);

  g_cb_count.store(0, std::memory_order_relaxed);
  auto before = fmtlog::stats();

  fmtlog::init({
    .filename = f1,
    .truncate = true,
    .level = fmtlog::Level::Debug,
    .poll_interval = 100us,
    .auto_start = true,
    .callback = counting_cb,
    .callback_min_level = fmtlog::Level::Info,
  });

  // Spawn 32 short-lived threads, logging 100 msgs each (total 3200 msgs)
  // while main thread concurrently switches header pattern, file, and callback.
  constexpr int kChurnThreads = 32;
  constexpr int kPerThread = 100;
  std::vector<std::jthread> thrs;
  thrs.reserve(kChurnThreads);
  for (int t = 0; t < kChurnThreads; ++t) {
    thrs.emplace_back([t]() {
      fmtlog::set_thread_name(fmt::format("churn_{}", t).c_str());
      for (int i = 0; i < kPerThread; ++i) {
        fmtlog::info("churn t={} i={}", t, i);
      }
    });
  }

  fmtlog::set_header_pattern("{YmdHMS} {l} [{t}] ");
  fmtlog::set_log_file(f2, true);
  fmtlog::set_flush_delay(5ms);
  fmtlog::set_flush_buf_size(16 * 1024);

  for (auto& th : thrs) {
    th.join();
  }
  // Ensure polling thread has reclaimed exited ThreadBuffers and flushed everything.
  fmtlog::stop_polling();
  fmtlog::flush();

  auto after = fmtlog::stats();
  CHECK(after.logged - before.logged == kChurnThreads * kPerThread);
  CHECK(after.write_errors == 0);
  CHECK(g_cb_count.load(std::memory_order_relaxed) == kChurnThreads * kPerThread);

  fmtlog::shutdown();
  // Logging after shutdown is safe (level is Off).
  fmtlog::info("should be ignored after shutdown");
  fmtlog::flush();

  // Re-init after shutdown must work cleanly!
  g_cb_count.store(0, std::memory_order_relaxed);
  fmtlog::init({
    .filename = f1,
    .truncate = true,
    .level = fmtlog::Level::Info,
    .callback = counting_cb,
    .callback_min_level = fmtlog::Level::Info,
  });
  fmtlog::info("after re-init");
  fmtlog::flush();
  CHECK(g_cb_count.load(std::memory_order_relaxed) == 1);

  fmtlog::shutdown();
  std::remove(f1);
  std::remove(f2);
}

int main() {
  test_odr_multi_tu();
  test_qfull_null_callback();
  test_thread_churn_and_dynamic_reconfig();
  std::printf("edge_cases_test passed\n");
  return 0;
}
