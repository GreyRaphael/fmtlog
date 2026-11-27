#define FMTLOG_QUEUE_SIZE 4096
#include "fmtlog/detail/clock.hpp"
#include "fmtlog/detail/spsc_queue.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <thread>
#include <vector>

#define CHECK(expr)                                                                                \
  do {                                                                                             \
    if (!(expr)) {                                                                                 \
      std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", #expr, __FILE__, __LINE__);               \
      std::abort();                                                                                \
    }                                                                                              \
  } while (false)

static void test_queue_basic_and_oversize() {
  using Q = fmtlog::detail::SPSCVarQueue;
  Q q;

  CHECK(q.front() == nullptr);
  CHECK(q.alloc(Q::max_payload_size() + 1) == nullptr);

  // Allocate & publish a message
  auto* h1 = q.alloc(12);
  CHECK(h1 != nullptr);
  h1->log_id = 42;
  std::memcpy(h1->payload(), "hello world", 12);
  h1->publish(12);

  const auto* f1 = q.front();
  CHECK(f1 != nullptr);
  CHECK(f1->log_id == 42);
  CHECK(f1->total_size() == 12 + sizeof(Q::MsgHeader));
  CHECK(std::memcmp(f1->payload(), "hello world", 12) == 0);
  q.pop();
  CHECK(q.front() == nullptr);
}

static void test_queue_wrap_and_concurrency() {
  using Q = fmtlog::detail::SPSCVarQueue;
  Q q;

  constexpr uint32_t kTotalMsgs = 200'000;
  std::atomic<bool> start{false};

  std::jthread producer([&]() {
    while (!start.load(std::memory_order_acquire)) {}
    for (uint32_t i = 0; i < kTotalMsgs; ++i) {
      uint32_t payload_sz = static_cast<uint32_t>(sizeof(uint32_t) + (i % 97));
      Q::MsgHeader* h = nullptr;
      while ((h = q.alloc(payload_sz)) == nullptr) {
        std::this_thread::yield();
      }
      h->log_id = i;
      auto* body = reinterpret_cast<uint8_t*>(h->payload());
      std::memcpy(body, &i, sizeof(i));
      for (uint32_t k = sizeof(uint32_t); k < payload_sz; ++k) {
        body[k] = static_cast<uint8_t>((i + k) & 0xFF);
      }
      h->publish(payload_sz);
    }
  });

  start.store(true, std::memory_order_release);
  uint32_t received = 0;
  while (received < kTotalMsgs) {
    const auto* h = q.front();
    if (!h) {
      std::this_thread::yield();
      continue;
    }
    CHECK(h->log_id == received);
    uint32_t payload_sz = h->payload_size();
    uint32_t expected_sz = static_cast<uint32_t>(sizeof(uint32_t) + (received % 97));
    CHECK(payload_sz == expected_sz);

    const auto* body = reinterpret_cast<const uint8_t*>(h->payload());
    uint32_t val = 0;
    std::memcpy(&val, body, sizeof(val));
    CHECK(val == received);
    for (uint32_t k = sizeof(uint32_t); k < payload_sz; ++k) {
      CHECK(body[k] == static_cast<uint8_t>((received + k) & 0xFF));
    }
    q.pop();
    ++received;
  }
  producer.join();
  CHECK(q.front() == nullptr);
}

static void test_tscns_and_date_cache() {
  fmtlog::detail::TSCNS clk;
  clk.init(1'000'000, 100'000'000);
  int64_t t1 = clk.rdns();
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  int64_t t2 = clk.rdns();
  CHECK(t2 > t1);
  clk.calibrate();
  int64_t t3 = clk.rdns();
  CHECK(t3 >= t2);

  // DateCache midnight rollover and backward step test using deterministic timestamps
  fmtlog::detail::DateCache dc;
  std::tm t_late{};
  t_late.tm_year = 2026 - 1900;
  t_late.tm_mon = 2; // March
  t_late.tm_mday = 15;
  t_late.tm_hour = 23;
  t_late.tm_min = 59;
  t_late.tm_sec = 59;
  t_late.tm_isdst = -1;
  std::time_t sec_late = std::mktime(&t_late);
  int64_t ns_late = static_cast<int64_t>(sec_late) * 1'000'000'000LL + 123456789LL;

  dc.update(ns_late);
  CHECK(dc.ymd() == "2026-03-15");
  CHECK(dc.hms_ns() == "23:59:59.123456789");

  // Same-second fast path (only nanoseconds change)
  dc.update(ns_late + 500'000'000LL);
  CHECK(dc.ymd() == "2026-03-15");
  CHECK(dc.hms_ns() == "23:59:59.623456789");

  // Advance 2 seconds -> crosses midnight into 2026-03-16
  int64_t ns_next = ns_late + 2'000'000'000LL;
  dc.update(ns_next);
  CHECK(dc.ymd() == "2026-03-16");
  CHECK(dc.hms_ns() == "00:00:01.123456789");

  // Backward step -> must go back to 2026-03-15, NOT clamp to 00:00:00
  dc.update(ns_late);
  CHECK(dc.ymd() == "2026-03-15");
  CHECK(dc.hms_ns() == "23:59:59.123456789");

  // Epoch timestamp 0 must initialize cleanly (not hit uninitialized fast path)
  fmtlog::detail::DateCache dc_epoch;
  dc_epoch.update(0);
  CHECK(dc_epoch.ymd().size() == 10);
  CHECK(dc_epoch.nanosecond() == "000000000");
}

int main() {
  test_queue_basic_and_oversize();
  test_queue_wrap_and_concurrency();
  test_tscns_and_date_cache();
  std::printf("clock_queue_test passed\n");
  return 0;
}
