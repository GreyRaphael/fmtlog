// Example 01: Quickstart - basic initialization, zero-macro C++20 API, and stats.

#include "fmtlog/fmtlog.hpp"

#include <chrono>

int main() {
  using namespace std::chrono_literals;

  // Initialize logger to stdout (set .filename = "app.log" to write to a file).
  fmtlog::init({
    .file = stdout,
    .level = fmtlog::Level::Debug,
    .flush_on = fmtlog::Level::Error,
    .poll_interval = 1ms,
  });

  fmtlog::set_thread_name("main");

  // 1. Modern zero-macro C++20 API (compile-time format check + source_location).
  fmtlog::debug("debug detail: pid={}", 1001);
  fmtlog::info("service {} ready on port {}", "gateway", 8080);
  fmtlog::warn("high memory watermark: {:.1f}%", 86.5);
  fmtlog::error("disk write timeout after {} ms", 250);

  // 2. High-performance macro API (auto FMT_COMPILE formatting).
  logi("handled {} requests in {} ms", 4096, 12);

  // 3. Flush queued logs, print stats, and shut down cleanly.
  fmtlog::flush();
  auto st = fmtlog::stats();
  fmtlog::info("summary: logged={} dropped={} errors={}", st.logged, st.dropped, st.write_errors);
  fmtlog::shutdown();
  return 0;
}
