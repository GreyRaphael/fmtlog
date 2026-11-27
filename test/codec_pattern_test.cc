#include "fmtlog/detail/codec.hpp"
#include "fmtlog/detail/pattern.hpp"
#include "fmtlog/detail/sink.hpp"

#include "test_util.hpp"

#include <fmt/ranges.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

struct NonTrivialTracker
{
  int v;
  static inline int dtor_count = 0;

  explicit NonTrivialTracker(int val) : v(val) {}
  NonTrivialTracker(const NonTrivialTracker& o) : v(o.v) {}
  NonTrivialTracker(NonTrivialTracker&& o) noexcept : v(o.v) { o.v = -1; }
  ~NonTrivialTracker() { ++dtor_count; }
};

template <>
struct fmt::formatter<NonTrivialTracker> : formatter<int>
{
  auto format(const NonTrivialTracker& obj, format_context& ctx) const {
    return formatter<int>::format(obj.v, ctx);
  }
};

struct alignas(32) AlignedTrivial
{
  uint64_t a;
  uint64_t b;
  uint64_t c;
  uint64_t d;
};

template <>
struct fmt::formatter<AlignedTrivial> : formatter<uint64_t>
{
  auto format(const AlignedTrivial& obj, format_context& ctx) const {
    return fmt::format_to(ctx.out(), "{}:{}", obj.a, obj.d);
  }
};

struct alignas(32) AlignedNonTrivial
{
  std::string s;
  explicit AlignedNonTrivial(std::string v) : s(std::move(v)) {}
};

template <>
struct fmt::formatter<AlignedNonTrivial> : formatter<fmt::string_view>
{
  auto format(const AlignedNonTrivial& obj, format_context& ctx) const {
    return fmt::formatter<fmt::string_view>::format(obj.s, ctx);
  }
};

struct ThrowingCopy
{
  int x;
  bool should_throw;
  ThrowingCopy(int v, bool thr) : x(v), should_throw(thr) {}
  ThrowingCopy(const ThrowingCopy& o) : x(o.x), should_throw(o.should_throw) {
    if (should_throw) {
      throw std::runtime_error("copy boom");
    }
  }
};

template <>
struct fmt::formatter<ThrowingCopy> : formatter<int>
{
  auto format(const ThrowingCopy& obj, format_context& ctx) const {
    return formatter<int>::format(obj.x, ctx);
  }
};

template <typename... Args>
static std::string roundtrip(fmt::format_string<fmtlog::detail::FormatArgType<Args>...> fmt_str,
                             Args&&... args) {
  using namespace fmtlog::detail;
  std::string unnamed = unname_format(fmt_str.str, args...);
  constexpr std::size_t kCstrCount = fmt::detail::count<(CStringArg<Args>)...>();
  std::size_t cstring_sizes[kCstrCount > 0 ? kCstrCount : 1]{};
  std::size_t sz = measure_args<0>(cstring_sizes, args...);

  alignas(64) char buf[4096]{};
  // Deliberately start at offset +3 or +8 to verify arbitrary alignment handling!
  char* start = buf + 3;
  char* end = encode_args<0>(cstring_sizes, start, std::forward<Args>(args)...);
  CHECK(static_cast<std::size_t>(end - start) <= sz);

  MemoryBuffer out;
  const char* dec_end = format_to_buffer<Args...>(unnamed, start, out);
  CHECK(dec_end == end);
  return std::string(out.data(), out.size());
}

static void test_embedded_nul_and_pointers() {
  using namespace fmt::literals;

  // Embedded NUL in std::string & std::string_view must NOT corrupt subsequent args!
  std::string bin("abc\0def", 7);
  std::string_view bin_sv(bin);
  int x = 123456;
  auto res = roundtrip("s=[{}], sv=[{}], x={}", bin, bin_sv, x);
  constexpr char kExpected[] = "s=[abc\0def], sv=[abc\0def], x=123456";
  CHECK(res.size() == sizeof(kExpected) - 1);
  CHECK(res == std::string(kExpected, sizeof(kExpected) - 1));

  // const void*, void*, nullptr, const char* = nullptr, null smart ptrs, valid ptrs
  int v = 42;
  const void* cvp = &v;
  void* vp = &v;
  const char* null_cstr = nullptr;
  char* null_mut_cstr = nullptr;
  int* null_iptr = nullptr;
  std::shared_ptr<int> null_sp;
  std::unique_ptr<int> null_up;
  auto sp = std::make_shared<int>(99);
  auto up = std::make_unique<int>(77);
  char arr[8] = "hi";
  const char* cs = "world";

  auto r_ptrs = roundtrip(
    "{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}",
    cvp, vp, nullptr, null_cstr, null_mut_cstr, null_iptr, null_sp, std::move(null_up), &v, sp,
    std::move(up), &arr);
  v = 100;
  *sp = 200;
  std::memcpy(arr, "bye", 4);
  // Wait: roundtrip already formatted synchronously above before mutations; test deferred below!
  CHECK(!r_ptrs.empty());
  CHECK(r_ptrs.find("(null)|(null)|(null)|(null)|(null)|42|99|77|hi") != std::string::npos);

  auto r_cstr = roundtrip("cs={:s}, arr={}", cs, arr);
  CHECK(r_cstr == "cs=world, arr=bye");

  // Deferred pointer dereferencing: encode before mutating pointees, decode after mutating.
  {
    using namespace fmtlog::detail;
    int dv = 10;
    auto dsp = std::make_shared<int>(20);
    std::string dstr = "before";
    std::size_t csz[1]{};
    alignas(64) char buf[512]{};
    char* end = encode_args<0>(csz, buf, &dv, dsp, &dstr);
    dv = 111;
    *dsp = 222;
    dstr = "after";
    MemoryBuffer out;
    const char* dec = format_to_buffer<int*, std::shared_ptr<int>&, std::string*>("{},{},{}", buf, out);
    CHECK(dec == end);
    CHECK(std::string(out.data(), out.size()) == "111,222,after");
  }
}

static void test_alignment_dtor_and_named_args() {
  using namespace fmt::literals;

  // Alignment >= 32 (both trivial & non-trivial)
  AlignedTrivial at{11, 22, 33, 44};
  AlignedNonTrivial ant("aligned_str");
  char pad_c = 'Z';
  auto r_align = roundtrip("{},{},{}", pad_c, at, ant);
  CHECK(r_align == "Z,11:44,aligned_str");

  // Non-trivial dtor & move tracking
  NonTrivialTracker::dtor_count = 0;
  {
    NonTrivialTracker obj(123);
    auto r = roundtrip("{}", obj);
    CHECK(r == "123");
    CHECK(NonTrivialTracker::dtor_count == 1);
    CHECK(obj.v == 123);
  }
  CHECK(NonTrivialTracker::dtor_count == 2);

  {
    NonTrivialTracker obj(456);
    auto r = roundtrip("{}", std::move(obj));
    CHECK(r == "456");
    CHECK(obj.v == -1);
    CHECK(NonTrivialTracker::dtor_count == 3);
  }
  CHECK(NonTrivialTracker::dtor_count == 4);

  // Named args + repeated placeholder (regression for unNameFormat leak & buffer overflow!)
  auto r_named = roundtrip(
    "{a}-{a}-{a}-{a}-{a}-{a}-{a}-{a}-{a}-{a}-{a}-{a}-{b:>4}",
    "b"_a = 7, "a"_a = std::string("X"));
  CHECK(r_named == "X-X-X-X-X-X-X-X-X-X-X-X-   7");

  // Exception safety during encode_args: already-encoded NonTrivialTracker must be destroyed!
  NonTrivialTracker::dtor_count = 0;
  bool threw = false;
  try {
    NonTrivialTracker ok(1);
    ThrowingCopy bad(2, true);
    std::size_t csz[1]{};
    alignas(64) char buf[1024]{};
    fmtlog::detail::encode_args<0>(csz, buf, ok, bad);
  }
  catch (const std::runtime_error&) {
    threw = true;
  }
  CHECK(threw);
  // 1 for `ok` copy inside buffer destroyed by DestroyGuard + 1 for local `ok` destroyed on unwind
  CHECK(NonTrivialTracker::dtor_count == 2);

  // Ranges & std::vector
  auto r_vec = roundtrip("vec={}", std::vector<int>{1, 2, 3});
  CHECK(r_vec == "vec=[1, 2, 3]");
}

static void test_pattern_and_sink() {
  fmtlog::detail::DateCache dc;
  std::tm t{};
  t.tm_year = 2026 - 1900;
  t.tm_mon = 10; // Nov
  t.tm_mday = 27;
  t.tm_hour = 14;
  t.tm_min = 5;
  t.tm_sec = 9;
  t.tm_isdst = -1;
  int64_t ts_ns = static_cast<int64_t>(std::mktime(&t)) * 1'000'000'000LL + 123456789LL;
  dc.update(ts_ns);

  fmtlog::detail::HeaderPattern pat;
  pat.compile("{YmdHMSF} {H}:{H} {s:<10} {l:*^7} [{fn:.4s}] [{t:>6}] {{ok}} ");
  fmtlog::detail::MemoryBuffer out;
  pat.format(out, dc, fmtlog::Level::Warn, "foo.cc:7", "/dir/foo.cc:7", "my_func", "w1");
  std::string hdr(out.data(), out.size());
  CHECK(hdr == "2026-11-27 14:05:09.123456789 14:14 foo.cc:7   **WRN** [my_f] [    w1] {ok} ");

  // Compiled format roundtrip (0 args, pointer NullableRef, dynamic precision fallback)
  {
    using namespace fmtlog::detail;
    alignas(64) char buf[512]{};
    MemoryBuffer mout;
    constexpr auto cf0 = FMT_COMPILE("plain text");
    const char* p0 = format_to_buffer_compiled<decltype(cf0)>({}, buf, mout);
    CHECK(p0 == buf);
    CHECK(std::string(mout.data(), mout.size()) == "plain text");

    mout.clear();
    int v = 55;
    std::size_t csz[1]{};
    char* end = encode_args<0>(csz, buf, &v, 3.14159, 2);
    constexpr auto cf1 = FMT_COMPILE("p={}, f={:.{}f}");
    const char* dec =
      format_to_buffer_compiled<decltype(cf1), int*, double, int>({}, buf, mout);
    CHECK(dec == end);
    CHECK(std::string(mout.data(), mout.size()) == "p=55, f=3.14");
  }

  // Invalid header pattern must throw
  for (const char* bad : {"{bad_placeholder}", "{l:d}", "{0}", "{s:05}", "{l:.}"}) {
    bool threw = false;
    try {
      pat.compile(bad);
    }
    catch (const fmt::format_error&) {
      threw = true;
    }
    CHECK(threw);
  }

  // FileSink binary write & fpos tracking
  std::string tmp_path_str = fmtlog_temp_path("fmtlog_sink_unit_test.bin");
  const char* tmp_path = tmp_path_str.c_str();
  std::remove(tmp_path);
  {
    fmtlog::detail::FileSink sink;
    fmtlog::detail::MemoryBuffer buf;
    uint64_t errs = 0;

    // Safe null FILE* handling
    sink.set_file(nullptr, true, buf, errs);
    CHECK(sink.handle() == nullptr);
    CHECK(errs == 0);

    std::FILE* fp = fmtlog::detail::FileSink::open_file_checked(tmp_path, true);
    sink.set_file(fp, true, buf, errs);
    buf.append(fmt::string_view("line1\nline2\n"));
    sink.flush(buf, errs);
    CHECK(errs == 0);
    CHECK(sink.file_pos() == 12);
    sink.close(buf, errs);
  }
  std::remove(tmp_path);
}

static void test_rotation() {
  namespace fs = std::filesystem;
  std::string rot_dir_str = fmtlog_temp_path("fmtlog_sink_rot_test");
  fs::path rot_dir(rot_dir_str);
  std::error_code ec;
  fs::remove_all(rot_dir, ec);
  fs::create_directories(rot_dir, ec);

  // 1. RotateMode::Size with max_files = 2
  {
    fs::path base = rot_dir / "size.log";
    fmtlog::detail::FileSink sink;
    fmtlog::detail::MemoryBuffer buf;
    uint64_t errs = 0;

    sink.open_path(base.string().c_str(), true,
                   fmtlog::RotateConfig{
                     .mode = fmtlog::RotateMode::Size,
                     .max_file_size = 20,
                     .max_files = 2,
                   },
                   buf, errs);
    CHECK(sink.active_path() == base.string());

    for (int i = 0; i < 4; ++i) {
      std::string payload(24, static_cast<char>('A' + i));
      buf.append(fmt::string_view(payload));
      sink.rotate_size(buf, errs);
    }
    CHECK(errs == 0);
    sink.close(buf, errs);

    CHECK(fs::exists(rot_dir / "size.log"));
    CHECK(fs::exists(rot_dir / "size.1.log"));
    CHECK(fs::exists(rot_dir / "size.2.log"));
    CHECK(!fs::exists(rot_dir / "size.3.log"));
  }

  // 2. RotateMode::Daily across deterministic dates with max_files = 2
  {
    fs::path base = rot_dir / "daily.log";
    fmtlog::detail::FileSink sink;
    fmtlog::detail::MemoryBuffer buf;
    uint64_t errs = 0;

    sink.open_path(base.string().c_str(), true,
                   fmtlog::RotateConfig{
                     .mode = fmtlog::RotateMode::Daily,
                     .max_files = 2,
                   },
                   buf, errs, 20261127);
    CHECK(sink.active_path() == (rot_dir / "daily.2026-11-27.log").string());
    buf.append(fmt::string_view("day1\n"));

    for (int32_t d : {20261128, 20261129, 20261130}) {
      CHECK(sink.needs_daily_rotate(d));
      sink.rotate_daily(d, buf, errs);
      buf.append(fmt::string_view("next\n"));
    }
    CHECK(errs == 0);
    sink.close(buf, errs);

    // Active (2026-11-30) + 2 newest archives (2026-11-28, 2026-11-29); 2026-11-27 pruned
    CHECK(!fs::exists(rot_dir / "daily.2026-11-27.log"));
    CHECK(fs::exists(rot_dir / "daily.2026-11-28.log"));
    CHECK(fs::exists(rot_dir / "daily.2026-11-29.log"));
    CHECK(fs::exists(rot_dir / "daily.2026-11-30.log"));
  }

  // 3. RotateMode::SizeAndDaily (same-day size rollovers + day change + max_files pruning)
  {
    fs::path base = rot_dir / "both.log";
    fmtlog::detail::FileSink sink;
    fmtlog::detail::MemoryBuffer buf;
    uint64_t errs = 0;

    sink.open_path(base.string().c_str(), true,
                   fmtlog::RotateConfig{
                     .mode = fmtlog::RotateMode::SizeAndDaily,
                     .max_file_size = 16,
                     .max_files = 2,
                   },
                   buf, errs, 20261127);

    for (int i = 0; i < 3; ++i) {
      buf.append(fmt::string_view("01234567890123456789"));
      sink.rotate_size(buf, errs);
    }
    sink.rotate_daily(20261128, buf, errs);
    buf.append(fmt::string_view("newday\n"));
    sink.close(buf, errs);
    CHECK(errs == 0);

    CHECK(fs::exists(rot_dir / "both.2026-11-28.log"));
    CHECK(fs::exists(rot_dir / "both.2026-11-27.log"));
    CHECK(fs::exists(rot_dir / "both.2026-11-27.3.log"));
    // Older archives .1 and .2 pruned by max_files = 2
    CHECK(!fs::exists(rot_dir / "both.2026-11-27.1.log"));
    CHECK(!fs::exists(rot_dir / "both.2026-11-27.2.log"));
  }

  fs::remove_all(rot_dir, ec);
}

int main() {
  test_embedded_nul_and_pointers();
  test_alignment_dtor_and_named_args();
  test_pattern_and_sink();
  test_rotation();
  std::printf("codec_pattern_test passed\n");
  return 0;
}
