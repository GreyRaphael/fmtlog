// Example 05: Runtime log header customization via fmtlog::set_header_pattern().

#include "fmtlog/fmtlog.hpp"

#include <cstdio>

static void emit_from_helper(const char* stage) {
  fmtlog::info("log from helper stage={}", stage);
}

int main() {
  fmtlog::init({
    .file = stdout,
    .level = fmtlog::Level::Info,
  });
  fmtlog::set_thread_name("main");

  // 1. Default header pattern: "{HMSf} {s:<16} {l}[{t:<6}] "
  std::puts("=== 1. Default pattern ===");
  fmtlog::info("using built-in default header pattern");
  // Flush queued records before switching so earlier logs keep the previous format.
  fmtlog::flush();

  // 2. Full date + microseconds + aligned file:line + function name ({fn})
  std::puts("\n=== 2. Full date + microseconds + function ({fn}) ===");
  fmtlog::set_header_pattern("{YmdHMSf} {s:<22} {l}[{t:<6}] ({fn}) ");
  fmtlog::info("in main");
  emit_from_helper("with_fn");
  fmtlog::flush();

  // 3. Weekday/month + millisecond precision
  std::puts("\n=== 3. Weekday/month + milliseconds ===");
  fmtlog::set_header_pattern("{a} {b} {d} {HMSe} [{l}][{t}] ");
  fmtlog::warn("human-readable date prefix: latency={} ms", 12);
  fmtlog::flush();

  // 4. Nanosecond precision ({YmdHMSF}) + full source path ({g})
  std::puts("\n=== 4. Nanoseconds + full path ({g}) ===");
  fmtlog::set_header_pattern("{YmdHMSF} {g} {l} ");
  emit_from_helper("full_path_ns");
  fmtlog::flush();

  // 5. Key-value structured header prefix
  std::puts("\n=== 5. Structured key-value prefix ===");
  fmtlog::set_header_pattern("ts={YmdHMS} lv={l} thr={t} msg=");
  fmtlog::info("user={} action=login", "alice");
  fmtlog::flush();

  // 6. Empty header pattern (raw log body only)
  std::puts("\n=== 6. Empty pattern (body only) ===");
  fmtlog::set_header_pattern("");
  fmtlog::info("raw payload without header prefix: code={}", 200);

  fmtlog::shutdown();
  return 0;
}
