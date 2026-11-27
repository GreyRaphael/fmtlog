// Example 04: Stateful LogCallback (Prometheus metrics collector + alert hook),
// queue-full monitoring, runtime file rotation switch, dynamic level tuning, and Stats.

#include "fmtlog/fmtlog.hpp"

#include <array>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <string>

struct PrometheusCollector
{
  std::array<std::atomic<uint64_t>, 5> logs_by_level{};
  std::atomic<uint64_t> bytes_total{0};
  std::atomic<uint64_t> alerts_total{0};

  static void on_log(const fmtlog::RecordView& rec, void* user_data) {
    auto* self = static_cast<PrometheusCollector*>(user_data);
    if (self == nullptr) return;

    auto idx = static_cast<std::size_t>(rec.level);
    if (idx < self->logs_by_level.size()) {
      self->logs_by_level[idx].fetch_add(1, std::memory_order_relaxed);
    }
    self->bytes_total.fetch_add(rec.message.size() + 1, std::memory_order_relaxed);

    if (static_cast<uint8_t>(rec.level) >= static_cast<uint8_t>(fmtlog::Level::Warn)) {
      self->alerts_total.fetch_add(1, std::memory_order_relaxed);
      std::printf("[ALERT cb] level=%.*s file_pos=%zu thr=%.*s body=%.*s\n",
                  static_cast<int>(fmtlog::level_name(rec.level).size()),
                  fmtlog::level_name(rec.level).data(), rec.file_pos,
                  static_cast<int>(rec.thread_name.size()), rec.thread_name.data(),
                  static_cast<int>(rec.message.size() - rec.body_pos),
                  rec.message.data() + rec.body_pos);
    }
  }

  void print_metrics() const {
    std::printf("# TYPE fmtlog_records_total counter\n");
    for (uint8_t i = 0; i <= static_cast<uint8_t>(fmtlog::Level::Error); ++i) {
      auto lv = static_cast<fmtlog::Level>(i);
      auto name = fmtlog::level_name(lv);
      std::printf("fmtlog_records_total{level=\"%.*s\"} %llu\n", static_cast<int>(name.size()),
                  name.data(),
                  static_cast<unsigned long long>(logs_by_level[i].load(std::memory_order_relaxed)));
    }
    std::printf("fmtlog_bytes_total %llu\n",
                static_cast<unsigned long long>(bytes_total.load(std::memory_order_relaxed)));
  }
};

static void on_queue_full(void* user_data) {
  auto* counter = static_cast<std::atomic<int>*>(user_data);
  if (counter != nullptr) {
    counter->fetch_add(1, std::memory_order_relaxed);
  }
}

int main() {
  namespace fs = std::filesystem;
  std::error_code ec;
  auto tmp_dir = fs::temp_directory_path(ec);
  std::string file_a =
    (!ec && !tmp_dir.empty()) ? (tmp_dir / "fmtlog_ex04_a.log").string() : "fmtlog_ex04_a.log";
  std::string file_b =
    (!ec && !tmp_dir.empty()) ? (tmp_dir / "fmtlog_ex04_b.log").string() : "fmtlog_ex04_b.log";
  std::remove(file_a.c_str());
  std::remove(file_b.c_str());

  PrometheusCollector prom;
  std::atomic<int> qfull_hits{0};

  // Pass &prom via callback_user_data cleanly without any global state.
  fmtlog::init({
    .filename = file_a.c_str(),
    .truncate = true,
    .level = fmtlog::Level::Info,
    .callback = &PrometheusCollector::on_log,
    .callback_min_level = fmtlog::Level::Info,
    .callback_user_data = &prom,
    .queue_full_callback = on_queue_full,
    .queue_full_user_data = &qfull_hits,
  });
  fmtlog::set_thread_name("monitor");

  // Debug is below Level::Info (ignored); Warn alerts via PrometheusCollector::on_log.
  fmtlog::debug("ignored debug message");
  fmtlog::info("normal info message in file_a");
  fmtlog::warn("disk usage at {}%", 91);
  fmtlog::flush();

  // Dynamically raise level to Warn and switch output to file_b.
  fmtlog::set_level(fmtlog::Level::Warn);
  fmtlog::set_log_file(file_b.c_str(), true);

  fmtlog::info("filtered out after set_level(Warn)");
  fmtlog::error("critical fault code={} in file_b", 503);

  fmtlog::shutdown();

  auto st = fmtlog::stats();
  std::printf("ex04 summary: logged=%llu dropped=%llu write_errors=%llu alerts=%llu qfull=%d\n",
              static_cast<unsigned long long>(st.logged),
              static_cast<unsigned long long>(st.dropped),
              static_cast<unsigned long long>(st.write_errors),
              static_cast<unsigned long long>(prom.alerts_total.load(std::memory_order_relaxed)),
              qfull_hits.load(std::memory_order_relaxed));
  prom.print_metrics();

  std::remove(file_a.c_str());
  std::remove(file_b.c_str());
  return 0;
}
