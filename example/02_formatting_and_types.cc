// Example 02: Formatting features - named args, ranges, custom formatter,
// deferred pointers, binary strings, and compile-time format strings (_cf).

#include "fmtlog/fmtlog.hpp"
#include <fmt/ranges.h>

#include <memory>
#include <string>
#include <vector>

struct Order
{
  int id;
  double price;
};

// Custom fmt::formatter for fmt 12.2.1 (note: format() must be const).
template <>
struct fmt::formatter<Order>
{
  constexpr auto parse(format_parse_context& ctx) { return ctx.begin(); }

  template <typename FormatContext>
  auto format(const Order& o, FormatContext& ctx) const {
    return fmt::format_to(ctx.out(), "Order(#{} @ {:.2f})", o.id, o.price);
  }
};

int main() {
  using namespace fmt::literals;

  fmtlog::init({
    .file = stdout,
    .level = fmtlog::Level::Info,
  });
  fmtlog::set_thread_name("fmt_ex");

  // 1. Named arguments and STL containers (via <fmt/ranges.h>).
  std::vector<int> ids{101, 102, 103};
  fmtlog::info("batch={ids} operator={op}", "ids"_a = ids, "op"_a = "alice");

  // 2. Custom formatted struct (copied by value into the lock-free queue).
  fmtlog::info("new order: {}", Order{.id = 77, .price = 19.95});

  // 3. Deferred dereference: raw pointers and shared_ptr are formatted by the backend,
  // while null pointers safely render as "(null)".
  int metric = 1;
  int* null_ptr = nullptr;
  auto shared_val = std::make_shared<int>(10);
  fmtlog::info("deferred ptr={} shared={} null={}", &metric, shared_val, null_ptr);
  metric = 42;
  *shared_val = 99;

  // 4. Binary-safe std::string containing embedded '\0' bytes.
  std::string packet("HDR\0BIN", 7);
  fmtlog::info("packet size={} raw={}", packet.size(), packet);

  // 5. Compile-time format string fast paths (_cf and fmtlog::compile).
#if FMTLOG_ENABLE_COMPILE
  fmtlog::info("cf fast path: code={}"_cf, 200);
  fmtlog::info(fmtlog::compile("cf with location: status={}"_cf), "OK");
#endif
  logi("macro auto-compiled: latency={} ns", 7);

  fmtlog::shutdown();
  return 0;
}
