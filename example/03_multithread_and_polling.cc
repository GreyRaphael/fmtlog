// Example 03: Multi-threaded logging with background polling, custom header pattern,
// rate limiting (log_limit / logil), and one-shot logging (log_once / FMTLOG_ONCE).

#include "fmtlog/fmtlog.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

static void print_log_preview(const std::string& path, int max_lines) {
  std::ifstream in(path);
  if (!in.is_open()) return;
  std::string line;
  int count = 0;
  std::printf("--- Preview (%s) ---\n", path.c_str());
  while (count < max_lines && std::getline(in, line)) {
    std::printf("%s\n", line.c_str());
    ++count;
  }
}

int main() {
  using namespace std::chrono_literals;
  namespace fs = std::filesystem;

  std::error_code ec;
  auto tmp_dir = fs::temp_directory_path(ec);
  std::string log_path =
    (!ec && !tmp_dir.empty()) ? (tmp_dir / "fmtlog_ex03.log").string() : "fmtlog_ex03.log";
  std::remove(log_path.c_str());

  // Enable background polling and include {fn} function name in headers.
  fmtlog::init({
    .filename = log_path.c_str(),
    .truncate = true,
    .level = fmtlog::Level::Info,
    .header_pattern = "{YmdHMSf} {s:<26} {l}[{t:<8}] ({fn}) ",
    .flush_buf_size = 32 * 1024,
    .poll_interval = 1ms,
    .auto_start = true,
  });

  // One-shot messages without registering persistent callsite memory.
  fmtlog::log_once(fmtlog::Level::Info, "startup banner via zero-macro log_once");
  FMTLOG_ONCE(fmtlog::Level::Info, "startup banner via FMTLOG_ONCE");

  // Launch 4 worker threads; ThreadBuffers are auto-allocated and reclaimed on exit.
  constexpr int kWorkers = 4;
  std::vector<std::thread> workers;
  workers.reserve(kWorkers);
  for (int id = 0; id < kWorkers; ++id) {
    workers.emplace_back([id]() {
      std::string tname = fmt::format("worker_{}", id);
      fmtlog::set_thread_name(tname.c_str());

      for (int i = 0; i < 10; ++i) {
        logil(10s, "heartbeat from worker {} iter={}", id, i);
        fmtlog::log_limit(10s, fmtlog::Level::Info, "zero-macro limit worker {} iter={}", id, i);
      }
      fmtlog::info("worker {} finished", id);
    });
  }

  for (auto& w : workers) {
    w.join();
  }

  // Stop background polling and flush everything before reading the log file.
  fmtlog::shutdown();

  auto st = fmtlog::stats();
  std::printf("ex03 complete: logged=%llu dropped=%llu write_errors=%llu\n",
              static_cast<unsigned long long>(st.logged),
              static_cast<unsigned long long>(st.dropped),
              static_cast<unsigned long long>(st.write_errors));

  print_log_preview(log_path, 8);
  std::remove(log_path.c_str());
  return 0;
}
