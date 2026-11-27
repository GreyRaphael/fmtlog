// Example 04: Real-time alert callback, queue-full monitoring, runtime file rotation,
// dynamic log level tuning, and Stats inspection.

#include "fmtlog/fmtlog.hpp"

#include <atomic>
#include <cstdio>
#include <string>

static std::atomic<int> g_alerts{0};

static void on_alert_record(const fmtlog::RecordView& rec) {
  g_alerts.fetch_add(1, std::memory_order_relaxed);
  std::printf("[ALERT cb] level=%.*s file_pos=%zu thr=%.*s body=%.*s\n",
              static_cast<int>(fmtlog::level_name(rec.level).size()),
              fmtlog::level_name(rec.level).data(), rec.file_pos,
              static_cast<int>(rec.thread_name.size()), rec.thread_name.data(),
              static_cast<int>(rec.message.size() - rec.body_pos),
              rec.message.data() + rec.body_pos);
}

static void on_queue_full(void* user_data) {
  auto* counter = static_cast<std::atomic<int>*>(user_data);
  if (counter != nullptr) {
    counter->fetch_add(1, std::memory_order_relaxed);
  }
}

int main() {
  const char* file_a = "/tmp/fmtlog_ex04_a.log";
  const char* file_b = "/tmp/fmtlog_ex04_b.log";
  std::remove(file_a);
  std::remove(file_b);

  std::atomic<int> qfull_hits{0};

  fmtlog::init({
    .filename = file_a,
    .truncate = true,
    .level = fmtlog::Level::Info,
    .callback = on_alert_record,
    .callback_min_level = fmtlog::Level::Warn,
    .queue_full_callback = on_queue_full,
    .queue_full_user_data = &qfull_hits,
  });
  fmtlog::set_thread_name("monitor");

  // Debug is below Level::Info (ignored); Warn triggers on_alert_record callback.
  fmtlog::debug("ignored debug message");
  fmtlog::info("normal info message in file_a");
  fmtlog::warn("disk usage at {}%", 91);
  fmtlog::flush();

  // Dynamically raise level to Warn and rotate output to file_b.
  fmtlog::set_level(fmtlog::Level::Warn);
  fmtlog::set_log_file(file_b, true);

  fmtlog::info("filtered out after set_level(Warn)");
  fmtlog::error("critical fault code={} in file_b", 503);

  fmtlog::shutdown();

  auto st = fmtlog::stats();
  std::printf("ex04 summary: logged=%llu dropped=%llu write_errors=%llu alerts=%d qfull=%d\n",
              static_cast<unsigned long long>(st.logged),
              static_cast<unsigned long long>(st.dropped),
              static_cast<unsigned long long>(st.write_errors),
              g_alerts.load(std::memory_order_relaxed),
              qfull_hits.load(std::memory_order_relaxed));

  std::remove(file_a);
  std::remove(file_b);
  return 0;
}
