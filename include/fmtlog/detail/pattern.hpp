#pragma once

#include "fmtlog/config.hpp"
#include "fmtlog/detail/clock.hpp"
#include "fmtlog/detail/codec.hpp"

#include <array>
#include <iterator>
#include <string>

namespace fmtlog::detail {

class HeaderPattern
{
public:
  HeaderPattern() { compile("{HMSf} {s:<16} {l}[{t:<6}] "); }

  void compile(fmt::string_view pattern) {
    struct TokenDef
    {
      fmt::string_view name;
      int index;
    };
    static constexpr std::array<TokenDef, 26> kTokens{{
      {"a", 0},      {"b", 1},      {"C", 2},      {"Y", 3},      {"m", 4},       {"d", 5},
      {"t", 6},      {"F", 7},      {"f", 8},      {"e", 9},      {"S", 10},      {"M", 11},
      {"H", 12},     {"l", 13},     {"s", 14},     {"g", 15},     {"fn", 16},     {"Ymd", 17},
      {"HMS", 18},   {"HMSe", 19},  {"HMSf", 20},  {"HMSF", 21},  {"YmdHMS", 22}, {"YmdHMSe", 23},
      {"YmdHMSf", 24}, {"YmdHMSF", 25},
    }};

    std::string compiled;
    compiled.reserve(pattern.size() + 16);

    const char* data = pattern.data();
    const std::size_t n = pattern.size();
    std::size_t i = 0;

    while (i < n) {
      char c = data[i];
      if (c == '}') {
        if (i + 1 < n && data[i + 1] == '}') {
          compiled.append("}}");
          i += 2;
        }
        else {
          fmt::report_error("unmatched '}' in header pattern");
        }
        continue;
      }
      if (c != '{') {
        compiled.push_back(c);
        ++i;
        continue;
      }
      if (i + 1 >= n) {
        fmt::report_error("unclosed '{' in header pattern");
      }
      if (data[i + 1] == '{') {
        compiled.append("{{");
        i += 2;
        continue;
      }

      compiled.push_back('{');
      ++i;
      if (!fmt::detail::is_name_start(data[i])) {
        fmt::report_error("header pattern requires named placeholders");
      }
      std::size_t start = i;
      while (i < n && (fmt::detail::is_name_start(data[i]) ||
                       ('0' <= data[i] && data[i] <= '9'))) {
        ++i;
      }
      fmt::string_view name(data + start, i - start);
      int idx = -1;
      for (const auto& tok : kTokens) {
        if (tok.name == name) {
          idx = tok.index;
          break;
        }
      }
      if (idx < 0) {
        fmt::report_error("unknown placeholder in header pattern");
      }
      fmt::format_to(std::back_inserter(compiled), "{}", idx);

      if (i < n && data[i] == ':') {
        int depth = 0;
        while (i < n) {
          char sc = data[i];
          if (sc == '{') {
            ++depth;
          }
          else if (sc == '}') {
            if (depth == 0) break;
            --depth;
          }
          compiled.push_back(sc);
          ++i;
        }
      }
      if (i >= n || data[i] != '}') {
        fmt::report_error("unclosed '{' in header pattern");
      }
      compiled.push_back('}');
      ++i;
    }

    // Validate format specifiers eagerly using sample string_view values.
    fmt::string_view sample("sample");
    (void)fmt::formatted_size(
      fmt::runtime(compiled), sample, sample, sample, sample, sample, sample, sample, sample,
      sample, sample, sample, sample, sample, sample, sample, sample, sample, sample, sample,
      sample, sample, sample, sample, sample, sample, sample);

    compiled_ = std::move(compiled);
  }

  void format(MemoryBuffer& out, const DateCache& dc, Level lv, fmt::string_view short_loc,
              fmt::string_view full_loc, fmt::string_view func, fmt::string_view thread_name) const {
    if (compiled_.empty()) return;

    auto a0 = dc.weekday();
    auto a1 = dc.month_name();
    auto a2 = dc.short_year();
    auto a3 = dc.year();
    auto a4 = dc.month();
    auto a5 = dc.day();
    auto a6 = thread_name;
    auto a7 = dc.nanosecond();
    auto a8 = dc.microsecond();
    auto a9 = dc.millisecond();
    auto a10 = dc.second();
    auto a11 = dc.minute();
    auto a12 = dc.hour();
    auto a13 = level_name(lv);
    auto a14 = short_loc;
    auto a15 = full_loc;
    auto a16 = func;
    auto a17 = dc.ymd();
    auto a18 = dc.hms();
    auto a19 = dc.hms_ms();
    auto a20 = dc.hms_us();
    auto a21 = dc.hms_ns();
    auto a22 = dc.ymd_hms();
    auto a23 = dc.ymd_hms_ms();
    auto a24 = dc.ymd_hms_us();
    auto a25 = dc.ymd_hms_ns();

    fmt::vformat_to(
      fmt::appender(out), fmt::string_view(compiled_),
      fmt::make_format_args(a0, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12, a13, a14, a15,
                            a16, a17, a18, a19, a20, a21, a22, a23, a24, a25));
  }

  fmt::string_view compiled_pattern() const noexcept { return compiled_; }

private:
  std::string compiled_;
};

} // namespace fmtlog::detail
