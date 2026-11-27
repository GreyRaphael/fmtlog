#pragma once

#include "fmtlog/config.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <thread>

#ifdef _MSC_VER
#  include <intrin.h>
#endif

namespace fmtlog::detail {

class TSCNS
{
public:
  static constexpr int64_t kNsPerSec = 1'000'000'000LL;

#if (defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))) ||                                \
  defined(__i386__) || defined(__x86_64__) || defined(__amd64__) || defined(__aarch64__) ||        \
  defined(__arm64__)
  static constexpr bool kHasHardwareTsc = true;
#else
  static constexpr bool kHasHardwareTsc = false;
#endif

  static FMTLOG_ALWAYS_INLINE int64_t rdtsc() noexcept {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    return static_cast<int64_t>(__rdtsc());
#elif defined(__i386__) || defined(__x86_64__) || defined(__amd64__)
    return static_cast<int64_t>(__builtin_ia32_rdtsc());
#elif defined(__aarch64__) || defined(__arm64__)
    uint64_t cnt = 0;
    asm volatile("mrs %0, cntvct_el0" : "=r"(cnt));
    return static_cast<int64_t>(cnt);
#else
    return rdsysns();
#endif
  }

  static FMTLOG_ALWAYS_INLINE int64_t rdsysns() noexcept {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count();
  }

  void init(int64_t init_calibrate_ns = 1'000'000,
            int64_t calibrate_interval_ns = 3 * kNsPerSec) noexcept {
    if constexpr (!kHasHardwareTsc) {
      return;
    }
    calibrate_interval_ns_ = calibrate_interval_ns;
    int64_t base_tsc = 0;
    int64_t base_ns = 0;
    sync_time(base_tsc, base_ns);
    int64_t expire_ns = base_ns + init_calibrate_ns;
    while (rdsysns() < expire_ns) {
      std::this_thread::yield();
    }
    int64_t delayed_tsc = 0;
    int64_t delayed_ns = 0;
    sync_time(delayed_tsc, delayed_ns);
    int64_t d_tsc = delayed_tsc - base_tsc;
    int64_t d_ns = delayed_ns - base_ns;
    double init_ns_per_tsc =
      (d_tsc > 0 && d_ns > 0) ? static_cast<double>(d_ns) / static_cast<double>(d_tsc) : 1.0;
    save_param(base_tsc, base_ns, 0, init_ns_per_tsc);
  }

  void calibrate() noexcept {
    if constexpr (!kHasHardwareTsc) {
      return;
    }
    if (rdtsc() < next_calibrate_tsc_) return;

    int64_t tsc = 0;
    int64_t ns = 0;
    sync_time(tsc, ns);
    int64_t d_tsc = tsc - writer_base_tsc_;
    double cur_ns_per_tsc = writer_ns_per_tsc_;
    if (d_tsc <= 0) {
      next_calibrate_tsc_ =
        tsc + static_cast<int64_t>(static_cast<double>(calibrate_interval_ns_) / cur_ns_per_tsc);
      return;
    }
    int64_t ns_err = tsc2ns(tsc) - ns;
    constexpr int64_t kMaxStepErrNs = 1'000'000;
    if (ns_err > kMaxStepErrNs) ns_err = kMaxStepErrNs;
    if (ns_err < -kMaxStepErrNs) ns_err = -kMaxStepErrNs;
    double denom = static_cast<double>(d_tsc) * cur_ns_per_tsc;
    double new_ns_per_tsc = cur_ns_per_tsc;
    if (denom > 0.0) {
      double candidate =
        cur_ns_per_tsc *
        (1.0 - static_cast<double>(ns_err + ns_err - base_ns_err_) / denom);
      if (candidate > cur_ns_per_tsc * 0.5 && candidate < cur_ns_per_tsc * 1.5) {
        new_ns_per_tsc = candidate;
      }
    }
    save_param(tsc, ns, ns_err, new_ns_per_tsc);
  }

  FMTLOG_ALWAYS_INLINE int64_t tsc2ns(int64_t tsc) const noexcept {
    if constexpr (!kHasHardwareTsc) {
      return tsc;
    }
    while (true) {
      uint32_t before_seq = param_seq_.load(std::memory_order_acquire) & ~1u;
      int64_t b_tsc = base_tsc_.load(std::memory_order_relaxed);
      int64_t b_ns = base_ns_.load(std::memory_order_relaxed);
      double scale = ns_per_tsc_.load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      uint32_t after_seq = param_seq_.load(std::memory_order_relaxed);
      if (before_seq == after_seq) [[likely]] {
        return b_ns + static_cast<int64_t>(static_cast<double>(tsc - b_tsc) * scale);
      }
    }
  }

  FMTLOG_ALWAYS_INLINE int64_t rdns() const noexcept { return tsc2ns(rdtsc()); }

  double get_tsc_ghz() const noexcept {
    if constexpr (!kHasHardwareTsc) {
      return 1.0;
    }
    return 1.0 / ns_per_tsc_.load(std::memory_order_relaxed);
  }

  static void sync_time(int64_t& tsc_out, int64_t& ns_out) noexcept {
#ifdef _MSC_VER
    constexpr int kN = 15;
#else
    constexpr int kN = 3;
#endif
    int64_t tsc[kN + 1]{};
    int64_t ns[kN + 1]{};

    tsc[0] = rdtsc();
    for (int i = 1; i <= kN; ++i) {
      ns[i] = rdsysns();
      tsc[i] = rdtsc();
    }

#ifdef _MSC_VER
    int j = 1;
    for (int i = 2; i <= kN; ++i) {
      if (ns[i] == ns[i - 1]) continue;
      tsc[j - 1] = tsc[i - 1];
      ns[j++] = ns[i];
    }
    --j;
    if (j < 2) {
      tsc_out = tsc[0] + ((tsc[1] - tsc[0]) >> 1);
      ns_out = ns[1];
      return;
    }
#else
    int j = kN + 1;
#endif

    int best = 1;
    for (int i = 2; i < j; ++i) {
      if (tsc[i] - tsc[i - 1] < tsc[best] - tsc[best - 1]) {
        best = i;
      }
    }
    tsc_out = tsc[best - 1] + ((tsc[best] - tsc[best - 1]) >> 1);
    ns_out = ns[best];
  }

private:
  void save_param(int64_t base_tsc, int64_t sys_ns, int64_t base_ns_err,
                  double new_ns_per_tsc) noexcept {
    writer_base_tsc_ = base_tsc;
    writer_ns_per_tsc_ = new_ns_per_tsc;
    base_ns_err_ = base_ns_err;
    next_calibrate_tsc_ =
      base_tsc +
      static_cast<int64_t>(static_cast<double>(calibrate_interval_ns_ - 1000) / new_ns_per_tsc);

    uint32_t seq = param_seq_.load(std::memory_order_relaxed);
    param_seq_.store(seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    base_tsc_.store(base_tsc, std::memory_order_relaxed);
    base_ns_.store(sys_ns + base_ns_err, std::memory_order_relaxed);
    ns_per_tsc_.store(new_ns_per_tsc, std::memory_order_relaxed);
    param_seq_.store(seq + 2, std::memory_order_release);
  }

  alignas(kCacheLineSize) std::atomic<uint32_t> param_seq_{0};
  std::atomic<int64_t> base_tsc_{0};
  std::atomic<int64_t> base_ns_{0};
  std::atomic<double> ns_per_tsc_{1.0};

  alignas(kCacheLineSize) int64_t writer_base_tsc_{0};
  double writer_ns_per_tsc_{1.0};
  int64_t calibrate_interval_ns_{3 * kNsPerSec};
  int64_t base_ns_err_{0};
  int64_t next_calibrate_tsc_{0};
};

template <std::size_t N>
struct FixedStr
{
  static_assert(N > 0, "FixedStr size must be > 0");
  static constexpr std::size_t kSize = N;
  static constexpr char kDigitPairs[201] =
    "0001020304050607080910111213141516171819"
    "2021222324252627282930313233343536373839"
    "4041424344454647484950515253545556575859"
    "6061626364656667686970717273747576777879"
    "8081828384858687888990919293949596979899";

  char s[N]{};

  static void format_uint(char* dst, std::size_t len, uint64_t num) noexcept {
    std::size_t idx = len;
    while (idx >= 2) {
      idx -= 2;
      auto pair_idx = static_cast<std::size_t>((num % 100) * 2);
      num /= 100;
      std::memcpy(dst + idx, kDigitPairs + pair_idx, 2);
    }
    if (idx == 1) {
      dst[0] = static_cast<char>('0' + (num % 10));
    }
  }

  void from_uint(uint64_t num) noexcept { format_uint(s, N, num); }

  void assign(const char* src) noexcept { std::memcpy(s, src, N); }

  fmt::string_view view() const noexcept { return {s, N}; }
};

inline void local_time(std::time_t raw_sec, std::tm& out) noexcept {
#ifdef _WIN32
  localtime_s(&out, &raw_sec);
#else
  localtime_r(&raw_sec, &out);
#endif
}

inline int32_t local_ymd_key(std::time_t raw_sec) noexcept {
  std::tm tm_info{};
  local_time(raw_sec, tm_info);
  return (1900 + tm_info.tm_year) * 10000 + (1 + tm_info.tm_mon) * 100 + tm_info.tm_mday;
}

// Thread-local/consumer-owned calendar and time formatting cache.
// Caches at hour granularity based on the record timestamp `ts_ns`, avoiding
// midnight drift, DST 1-hour shifts, and non-thread-safe std::localtime().
class DateCache
{
public:
  DateCache() noexcept { std::memcpy(datetime_, "0000-00-00 00:00:00.000000000", 29); }

  void update(int64_t ts_ns) noexcept {
    if (ts_ns < 0) ts_ns = 0;
    int64_t sub_ns = ts_ns - last_sec_ns_;
    if (sub_ns >= 0 && sub_ns < 1'000'000'000LL) [[likely]] {
      FixedStr<9>::format_uint(datetime_ + 20, 9, static_cast<uint64_t>(sub_ns));
      return;
    }
    if (ts_ns < hour_start_ns_ || ts_ns >= hour_end_ns_) [[unlikely]] {
      recompute_hour(ts_ns);
    }
    uint64_t rem = static_cast<uint64_t>(ts_ns - hour_start_ns_);
    uint64_t sec_in_hour = rem / 1'000'000'000ULL;
    uint64_t ns_in_sec = rem % 1'000'000'000ULL;
    last_sec_ns_ = hour_start_ns_ + static_cast<int64_t>(sec_in_hour) * 1'000'000'000LL;
    FixedStr<9>::format_uint(datetime_ + 20, 9, ns_in_sec);
    FixedStr<2>::format_uint(datetime_ + 17, 2, sec_in_hour % 60ULL);
    FixedStr<2>::format_uint(datetime_ + 14, 2, sec_in_hour / 60ULL);
  }

  int32_t ymd_key() const noexcept { return ymd_key_; }
  fmt::string_view weekday() const noexcept { return {weekday_, 3}; }
  fmt::string_view month_name() const noexcept { return {month_name_, 3}; }
  fmt::string_view short_year() const noexcept { return {datetime_ + 2, 2}; }
  fmt::string_view year() const noexcept { return {datetime_ + 0, 4}; }
  fmt::string_view month() const noexcept { return {datetime_ + 5, 2}; }
  fmt::string_view day() const noexcept { return {datetime_ + 8, 2}; }
  fmt::string_view hour() const noexcept { return {datetime_ + 11, 2}; }
  fmt::string_view minute() const noexcept { return {datetime_ + 14, 2}; }
  fmt::string_view second() const noexcept { return {datetime_ + 17, 2}; }
  fmt::string_view millisecond() const noexcept { return {datetime_ + 20, 3}; }
  fmt::string_view microsecond() const noexcept { return {datetime_ + 20, 6}; }
  fmt::string_view nanosecond() const noexcept { return {datetime_ + 20, 9}; }
  fmt::string_view ymd() const noexcept { return {datetime_ + 0, 10}; }
  fmt::string_view hms() const noexcept { return {datetime_ + 11, 8}; }
  fmt::string_view hms_ms() const noexcept { return {datetime_ + 11, 12}; }
  fmt::string_view hms_us() const noexcept { return {datetime_ + 11, 15}; }
  fmt::string_view hms_ns() const noexcept { return {datetime_ + 11, 18}; }
  fmt::string_view ymd_hms() const noexcept { return {datetime_ + 0, 19}; }
  fmt::string_view ymd_hms_ms() const noexcept { return {datetime_ + 0, 23}; }
  fmt::string_view ymd_hms_us() const noexcept { return {datetime_ + 0, 26}; }
  fmt::string_view ymd_hms_ns() const noexcept { return {datetime_ + 0, 29}; }

private:
  void recompute_hour(int64_t ts_ns) noexcept {
    static constexpr const char* kWeekdays[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static constexpr const char* kMonths[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    std::time_t raw_sec = static_cast<std::time_t>(ts_ns / 1'000'000'000LL);
    std::tm tm_info{};
    local_time(raw_sec, tm_info);
    int64_t offset_in_hour = static_cast<int64_t>(tm_info.tm_min) * 60LL + tm_info.tm_sec;
    int64_t hour_start_sec = static_cast<int64_t>(raw_sec) - offset_in_hour;
    hour_start_ns_ = hour_start_sec * 1'000'000'000LL;
    hour_end_ns_ = hour_start_ns_ + 3600LL * 1'000'000'000LL;

    int year = 1900 + tm_info.tm_year;
    int month = 1 + tm_info.tm_mon;
    int day = tm_info.tm_mday;
    ymd_key_ = year * 10000 + month * 100 + day;

    FixedStr<4>::format_uint(datetime_ + 0, 4, static_cast<uint64_t>(year));
    FixedStr<2>::format_uint(datetime_ + 5, 2, static_cast<uint64_t>(month));
    FixedStr<2>::format_uint(datetime_ + 8, 2, static_cast<uint64_t>(day));
    FixedStr<2>::format_uint(datetime_ + 11, 2, static_cast<uint64_t>(tm_info.tm_hour));

    int wday = (tm_info.tm_wday >= 0 && tm_info.tm_wday < 7) ? tm_info.tm_wday : 0;
    int mon = (tm_info.tm_mon >= 0 && tm_info.tm_mon < 12) ? tm_info.tm_mon : 0;
    std::memcpy(weekday_, kWeekdays[wday], 3);
    std::memcpy(month_name_, kMonths[mon], 3);
  }

  int64_t hour_start_ns_{0};
  int64_t hour_end_ns_{-1};
  int64_t last_sec_ns_{-1'000'000'001LL};
  int32_t ymd_key_{0};
  char datetime_[29]{};
  char weekday_[3]{'S', 'u', 'n'};
  char month_name_[3]{'J', 'a', 'n'};
};

} // namespace fmtlog::detail
