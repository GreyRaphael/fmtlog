#define FMTLOG_BLOCK 1
#include "fmtlog/fmtlog.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#define CHECK(expr)                                                                                \
  do {                                                                                             \
    if (!(expr)) {                                                                                 \
      std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", #expr, __FILE__, __LINE__);               \
      std::abort();                                                                                \
    }                                                                                              \
  } while (false)

int main() {
  using namespace std::chrono_literals;
  constexpr int kThreads = 4;
  constexpr int kPerThread = 50'000;

  const char* log_path = "/tmp/fmtlog_mt_test.log";
  std::remove(log_path);

  fmtlog::init({
    .filename = log_path,
    .truncate = true,
    .level = fmtlog::Level::Info,
    .flush_buf_size = 64 * 1024,
    .poll_interval = 100us,
    .auto_start = true,
  });

  std::atomic<int> ready{0};
  std::vector<std::jthread> workers;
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
  std::printf("multithread_test: logged=%llu dropped=%llu write_errors=%llu\n",
              static_cast<unsigned long long>(st.logged),
              static_cast<unsigned long long>(st.dropped),
              static_cast<unsigned long long>(st.write_errors));
  CHECK(st.logged == static_cast<uint64_t>(kThreads) * kPerThread);
  CHECK(st.dropped == 0);
  CHECK(st.write_errors == 0);

  fmtlog::close_log_file();
  std::remove(log_path);
  return 0;
}
