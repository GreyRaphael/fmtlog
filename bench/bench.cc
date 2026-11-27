#include "fmtlog/fmtlog.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#ifndef FMTLOG_BENCH_MT_ONLY
template <typename Fn>
static void run_frontend_case(const char* name, Fn&& fn) {
  constexpr int kRecords = 10'000;
  fmtlog::flush();
  auto before_stats = fmtlog::stats();

  fn(0);
  fmtlog::flush();

  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < kRecords; ++i) {
    fn(i);
  }
  auto t1 = std::chrono::steady_clock::now();
  double avg_ns =
    static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()) /
    kRecords;

  fmtlog::flush();
  auto after_stats = fmtlog::stats();
  uint64_t dropped = after_stats.dropped - before_stats.dropped;

  std::vector<double> samples(kRecords);
  auto& tscns = fmtlog::detail::Engine::instance().tscns();
  double ghz = tscns.get_tsc_ghz();

  int64_t overhead_sum = 0;
  for (int i = 0; i < 1000; ++i) {
    int64_t a = fmtlog::detail::TSCNS::rdtsc();
    int64_t b = fmtlog::detail::TSCNS::rdtsc();
    overhead_sum += (b - a);
  }
  double rdtsc_overhead = static_cast<double>(overhead_sum) / 1000.0;

  for (int i = 0; i < kRecords; ++i) {
    int64_t a = fmtlog::detail::TSCNS::rdtsc();
    fn(i);
    int64_t b = fmtlog::detail::TSCNS::rdtsc();
    double ns = std::max(0.0, (static_cast<double>(b - a) - rdtsc_overhead) / ghz);
    samples[static_cast<std::size_t>(i)] = ns;
  }
  fmtlog::flush();

  std::sort(samples.begin(), samples.end());
  double p50 = samples[kRecords * 50 / 100];
  double p99 = samples[kRecords * 99 / 100];
  double p999 = samples[kRecords * 999 / 1000];

  fmt::print("{:<32} avg={:6.2f} ns  p50={:6.2f} ns  p99={:6.2f} ns  p99.9={:6.2f} ns  drop={}\n",
             name, avg_ns, p50, p99, p999, dropped);
}

static void run_backend_throughput() {
#ifdef _WIN32
  const char* null_sink = "NUL";
#else
  const char* null_sink = "/dev/null";
#endif
  fmtlog::init({
    .filename = null_sink,
    .truncate = true,
    .level = fmtlog::Level::Info,
    .header_pattern = "{HMSf} {s:<16} {l}[{t:<6}] ",
    .flush_buf_size = 64 * 1024,
  });
  fmtlog::set_thread_name("bench");
  std::string sample_str = "hello_fmtlog_world";

  constexpr int kRounds = 5;
  std::vector<double> mps;
  for (int r = 0; r < kRounds; ++r) {
    double poll_sec = 0.0;
    constexpr int kChunks = 20;
    constexpr int kPerChunk = 10'000;
    for (int c = 0; c < kChunks; ++c) {
      for (int i = 0; i < kPerChunk; ++i) {
        logi("backend str={}, id={}, val={:.2f}", sample_str, i, i * 1.25);
      }
      auto t0 = std::chrono::steady_clock::now();
      fmtlog::flush();
      auto t1 = std::chrono::steady_clock::now();
      poll_sec += std::chrono::duration<double>(t1 - t0).count();
    }
    mps.push_back((static_cast<double>(kChunks * kPerChunk) / 1e6) / poll_sec);
  }
  std::sort(mps.begin(), mps.end());
  fmt::print("Backend (format+/dev/null)       median={:6.2f} M msg/s\n", mps[kRounds / 2]);
  fmtlog::close_log_file();
}

static void run_single_thread_benchmarks() {
  using namespace fmt::literals;
  fmtlog::init({.level = fmtlog::Level::Info});
  fmtlog::close_log_file();
  fmtlog::set_callback(nullptr);
  fmtlog::preallocate();

  std::string sample_str = "hello_fmtlog_world";

  fmt::print("=== Single-thread Front-end Latency (10,000 msgs/case) ===\n");
  run_frontend_case("Macro: staticString", [](int) { logi("Simple static log message"); });
  run_frontend_case("Macro: singleInteger", [](int i) { logi("Single integer arg: {}", i); });
  run_frontend_case("Macro: twoIntegers",
                    [](int i) { logi("Two integer args: {}, {}", i, i + 1); });
  run_frontend_case("Macro: singleDouble",
                    [](int i) { logi("Single double arg: {:.3f}", i * 1.25); });
  run_frontend_case("Macro: stringAndInt",
                    [&](int i) { logi("Mixed str={}, id={}", sample_str, i); });
  run_frontend_case("Macro: logOnce",
                    [](int i) { logio("Once integer arg: {}", i); });

  run_frontend_case("C++20: staticString", [](int) { fmtlog::info("Simple static log message"); });
  run_frontend_case("C++20: singleInteger",
                    [](int i) { fmtlog::info("Single integer arg: {}", i); });
  run_frontend_case("C++20: stringAndInt",
                    [&](int i) { fmtlog::info("Mixed str={}, id={}", sample_str, i); });
  run_frontend_case("C++20 _cf: singleInteger",
                    [](int i) { fmtlog::info("Single integer arg: {}"_cf, i); });
  run_frontend_case("C++20 _cf: stringAndInt",
                    [&](int i) { fmtlog::info("Mixed str={}, id={}"_cf, sample_str, i); });

  run_backend_throughput();
}
#else

static void bench_cb(const fmtlog::RecordView& rec, void* user_data) {
  auto* bytes = static_cast<std::atomic<uint64_t>*>(user_data);
  if (bytes != nullptr) {
    bytes->fetch_add(rec.message.size() + 1, std::memory_order_relaxed);
  }
}

enum class MtMode
{
  Macro,
  Cpp20Runtime,
  Cpp20Compiled,
};

static void run_multithread_throughput(MtMode mode) {
  using namespace std::chrono_literals;
  using namespace fmt::literals;
  constexpr int kThreads = 4;
  constexpr int kPerThread = 250'000;
  constexpr uint64_t kTotal = static_cast<uint64_t>(kThreads) * kPerThread;

  std::error_code ec;
  auto tmp_dir = std::filesystem::temp_directory_path(ec);
  std::string path_str =
    (!ec && !tmp_dir.empty()) ? (tmp_dir / "fmtlog_bench_mt.log").string() : "fmtlog_bench_mt.log";
  const char* path = path_str.c_str();
  std::remove(path);
  std::atomic<uint64_t> cb_bytes{0};

  auto before = fmtlog::stats();
  fmtlog::init({
    .filename = path,
    .truncate = true,
    .level = fmtlog::Level::Info,
    .header_pattern = "{HMSf} {s:<16} {l}[{t:<6}] ",
    .flush_buf_size = 64 * 1024,
    .poll_interval = 1ns,
    .auto_start = true,
    .callback = bench_cb,
    .callback_min_level = fmtlog::Level::Info,
    .callback_user_data = &cb_bytes,
  });

  std::atomic<int> ready{0};
  std::vector<std::thread> thrs;
  thrs.reserve(kThreads);

  for (int tid = 0; tid < kThreads; ++tid) {
    thrs.emplace_back([tid, &ready, mode]() {
      fmtlog::set_thread_name(fmt::format("t{}", tid).c_str());
      ready.fetch_add(1, std::memory_order_release);
      while (ready.load(std::memory_order_acquire) < kThreads) {
        std::this_thread::yield();
      }
      if (mode == MtMode::Macro) {
        for (int i = 0; i < kPerThread; ++i) {
          logi("mt bench thread={}, seq={}", tid, i);
        }
      }
      else if (mode == MtMode::Cpp20Runtime) {
        for (int i = 0; i < kPerThread; ++i) {
          fmtlog::info("mt bench thread={}, seq={}", tid, i);
        }
      }
      else {
        for (int i = 0; i < kPerThread; ++i) {
          fmtlog::info("mt bench thread={}, seq={}"_cf, tid, i);
        }
      }
    });
  }

  while (ready.load(std::memory_order_acquire) < kThreads) {
    std::this_thread::yield();
  }
  auto t0 = std::chrono::steady_clock::now();
  for (auto& t : thrs) {
    t.join();
  }
  fmtlog::stop_polling();
  fmtlog::flush();
  auto t1 = std::chrono::steady_clock::now();

  double sec = std::chrono::duration<double>(t1 - t0).count();
  auto after = fmtlog::stats();
  uint64_t logged = after.logged - before.logged;
  uint64_t dropped = after.dropped - before.dropped;
  uint64_t bytes = cb_bytes.load(std::memory_order_relaxed);

  const char* label = (mode == MtMode::Macro) ? "Macro"
                      : (mode == MtMode::Cpp20Runtime ? "C++20" : "C++20 _cf");
  fmt::print("MT {:<10} (4x250k): logged={} dropped={} elapsed={:.3f}s throughput={:.2f} M msg/s, "
             "{:.1f} MB/s\n",
             label, logged, dropped, sec, (static_cast<double>(logged) / 1e6) / sec,
             (static_cast<double>(bytes) / (1000.0 * 1000.0)) / sec);

  if (logged != kTotal || dropped != 0 || after.write_errors != 0) {
    std::fprintf(stderr, "MT benchmark invariant failed!\n");
    std::abort();
  }

  fmtlog::close_log_file();
  std::remove(path);
}
#endif

int main() {
#ifdef FMTLOG_BENCH_MT_ONLY
  run_multithread_throughput(MtMode::Macro);
  run_multithread_throughput(MtMode::Cpp20Runtime);
  run_multithread_throughput(MtMode::Cpp20Compiled);
  run_multithread_throughput(MtMode::Macro);
  run_multithread_throughput(MtMode::Cpp20Runtime);
  run_multithread_throughput(MtMode::Cpp20Compiled);
#else
  run_single_thread_benchmarks();
#endif
  return 0;
}
