#include "fmtlog/fmtlog.hpp"
#include "test_util.hpp"

int main() {
  static_assert(fmtlog::level_name(fmtlog::Level::Info) == "INF");
  static_assert(fmtlog::kCacheLineSize == 64);

  fmtlog::Config cfg{
    .level = fmtlog::Level::Debug,
    .flush_on = fmtlog::Level::Error,
  };
  CHECK(cfg.level == fmtlog::Level::Debug);
  CHECK(cfg.flush_on == fmtlog::Level::Error);

  fmtlog::Stats st{};
  CHECK(st.logged == 0 && st.dropped == 0 && st.write_errors == 0);

  auto formatted = fmt::format("fmt version {}", FMT_VERSION);
  CHECK(formatted == "fmt version 120201");
  return 0;
}
