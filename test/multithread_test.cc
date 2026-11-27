#define FMTLOG_BLOCK 1
#include "fmtlog/fmtlog.hpp"
#include "test_util.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

static void counting_cb(const fmtlog::RecordView&, void* user_data) {
  auto* cnt = static_cast<std::atomic<uint64_t>*>(user_data);
  if (cnt != nullptr) {
    cnt->fetch_add(1, std::memory_order_relaxed);
  }
}

int main() {
  using namespace std::chrono_literals;
  std::string log_path_str = fmtlog_temp_path("fmtlog_mt_test.log");
  std::string reconfig_path_str = fmtlog_temp_path("fmtlog_mt_reconfig.log");
  const char* log_path = log_path_str.c_str();
  const char* reconfig_path = reconfig_path_str.c_str();
  std::remove(log_path);
  std::remove(reconfig_path);

  // Phase 1: 4-thread sustained throughput under FMTLOG_BLOCK=1 (zero drop)
  constexpr int kThreads = 4;
  constexpr int kPerThread = 50'000;

  fmtlog::init({
    .filename = log_path,
    .truncate = true,
    .level = fmtlog::Level::Info,
    .flush_buf_size = 64 * 1024,
    .poll_interval = 100us,
    .auto_start = true,
  });

  std::atomic<int> ready{0};
  std::vector<std::thread> workers;
  workers.reserve(kThreads);

  for (int tid = 0; tid < kThreads; ++tid) {
    workers.emplace_back([tid, &ready]() {
      auto tname = fmt::format("worker_{}", tid);
      fmtlog::set_thread_name(tname.c_str());
      ready.fetch_add(1, std::memory_order_release);
      while (ready.load(std::memory_order_acquire) < kThreads) {
        std::this_thread::yield();
      }
      for (int i = 0; i < kPerThread; ++i) {
        if ((i & 1) == 0) {
          logi("macro tid={} seq={}", tid, i);
        }
        else {
          fmtlog::info("cpp20 tid={} seq={}", tid, i);
        }
      }
    });
  }

  for (auto& w : workers) {
    w.join();
  }
  fmtlog::stop_polling();
  fmtlog::flush();

  auto st = fmtlog::stats();
  CHECK(st.logged == static_cast<uint64_t>(kThreads) * kPerThread);
  CHECK(st.dropped == 0);
  CHECK(st.write_errors == 0);

  // Phase 2: 32 short-lived churn threads + concurrent dynamic reconfiguration
  constexpr int kChurnThreads = 32;
  constexpr int kChurnPerThread = 100;
  std::atomic<uint64_t> cb_count{0};
  auto before_churn = fmtlog::stats();

  fmtlog::init({
    .filename = log_path,
    .truncate = true,
    .level = fmtlog::Level::Debug,
    .poll_interval = 100us,
    .auto_start = true,
    .callback = counting_cb,
    .callback_min_level = fmtlog::Level::Info,
    .callback_user_data = &cb_count,
  });

  std::vector<std::thread> churn_thrs;
  churn_thrs.reserve(kChurnThreads);
  for (int t = 0; t < kChurnThreads; ++t) {
    churn_thrs.emplace_back([t]() {
      fmtlog::set_thread_name(fmt::format("churn_{}", t).c_str());
      for (int i = 0; i < kChurnPerThread; ++i) {
        fmtlog::info("churn t={} i={}", t, i);
      }
    });
  }

  fmtlog::set_header_pattern("{YmdHMS} {l} [{t}] ");
  fmtlog::set_log_file(reconfig_path, true);
  fmtlog::set_flush_delay(5ms);
  fmtlog::set_flush_buf_size(16 * 1024);

  for (auto& th : churn_thrs) {
    th.join();
  }
  fmtlog::stop_polling();
  fmtlog::flush();

  auto after_churn = fmtlog::stats();
  CHECK(after_churn.logged - before_churn.logged == kChurnThreads * kChurnPerThread);
  CHECK(after_churn.dropped == 0);
  CHECK(after_churn.write_errors == 0);
  CHECK(cb_count.load(std::memory_order_relaxed) == kChurnThreads * kChurnPerThread);

  fmtlog::shutdown();
  std::remove(log_path);
  std::remove(reconfig_path);

  std::printf("multithread_test passed: logged=%llu\n",
              static_cast<unsigned long long>(after_churn.logged));
  return 0;
}
