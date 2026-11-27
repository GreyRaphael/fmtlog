#pragma once

#include "fmtlog/config.hpp"
#include "fmtlog/detail/clock.hpp"
#include "fmtlog/detail/codec.hpp"

#include <array>
#include <cstdint>
#include <iterator>
#include <string>
#include <vector>

namespace fmtlog::detail {

class HeaderPattern
{
public:
  HeaderPattern() { compile("{HMSf} {s:<16} {l}[{t:<6}] "); }

  void compile(fmt::string_view pattern) {
    struct TokenDef
    {
      fmt::string_view name;
      uint8_t id;
    };
    static constexpr std::array<TokenDef, 26> kTokens{{
      {"a", 0},       {"b", 1},       {"C", 2},      {"Y", 3},      {"m", 4},       {"d", 5},
      {"t", 6},       {"F", 7},       {"f", 8},      {"e", 9},      {"S", 10},      {"M", 11},
      {"H", 12},      {"l", 13},      {"s", 14},     {"g", 15},     {"fn", 16},     {"Ymd", 17},
      {"HMS", 18},    {"HMSe", 19},   {"HMSf", 20},  {"HMSF", 21},  {"YmdHMS", 22}, {"YmdHMSe", 23},
      {"YmdHMSf", 24}, {"YmdHMSF", 25},
    }};

    std::array<int8_t, 26> token_to_slot{};
    token_to_slot.fill(-1);
    std::vector<uint8_t> used_tokens;
    used_tokens.reserve(8);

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
      int token_id = -1;
      for (const auto& tok : kTokens) {
        if (tok.name == name) {
          token_id = tok.id;
          break;
        }
      }
      if (token_id < 0) {
        fmt::report_error("unknown placeholder in header pattern");
      }

      int8_t& slot = token_to_slot[static_cast<std::size_t>(token_id)];
      if (slot < 0) {
        slot = static_cast<int8_t>(used_tokens.size());
        used_tokens.push_back(static_cast<uint8_t>(token_id));
      }
      fmt::format_to(std::back_inserter(compiled), "{}", static_cast<int>(slot));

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
    std::array<fmt::basic_format_arg<fmt::format_context>, 26> sample_args{};
    fmt::string_view sample("sample");
    for (std::size_t k = 0; k < used_tokens.size(); ++k) {
      sample_args[k] = fmt::basic_format_arg<fmt::format_context>(sample);
    }
    auto cbuf = fmt::detail::counting_buffer<char>();
    fmt::detail::vformat_to(
      cbuf, fmt::string_view(compiled),
      fmt::basic_format_args<fmt::format_context>(sample_args.data(),
                                                  static_cast<int>(used_tokens.size())));

    compiled_ = std::move(compiled);
    used_tokens_ = std::move(used_tokens);
  }

  FMTLOG_ALWAYS_INLINE void format(MemoryBuffer& out, const DateCache& dc, Level lv,
                                   fmt::string_view short_loc, fmt::string_view full_loc,
                                   fmt::string_view func, fmt::string_view thread_name) const {
    if (compiled_.empty()) return;

    std::array<fmt::basic_format_arg<fmt::format_context>, 26> arg_buf;
    const std::size_t count = used_tokens_.size();
    for (std::size_t idx = 0; idx < count; ++idx) {
      arg_buf[idx] = fmt::basic_format_arg<fmt::format_context>(
        resolve_token(used_tokens_[idx], dc, lv, short_loc, full_loc, func, thread_name));
    }

    fmt::vformat_to(
      fmt::appender(out), fmt::string_view(compiled_),
      fmt::basic_format_args<fmt::format_context>(arg_buf.data(), static_cast<int>(count)));
  }

  fmt::string_view compiled_pattern() const noexcept { return compiled_; }

private:
  static FMTLOG_ALWAYS_INLINE fmt::string_view resolve_token(
    uint8_t id, const DateCache& dc, Level lv, fmt::string_view short_loc,
    fmt::string_view full_loc, fmt::string_view func, fmt::string_view thread_name) noexcept {
    switch (id) {
      case 0: return dc.weekday();
      case 1: return dc.month_name();
      case 2: return dc.short_year();
      case 3: return dc.year();
      case 4: return dc.month();
      case 5: return dc.day();
      case 6: return thread_name;
      case 7: return dc.nanosecond();
      case 8: return dc.microsecond();
      case 9: return dc.millisecond();
      case 10: return dc.second();
      case 11: return dc.minute();
      case 12: return dc.hour();
      case 13: return level_name(lv);
      case 14: return short_loc;
      case 15: return full_loc;
      case 16: return func;
      case 17: return dc.ymd();
      case 18: return dc.hms();
      case 19: return dc.hms_ms();
      case 20: return dc.hms_us();
      case 21: return dc.hms_ns();
      case 22: return dc.ymd_hms();
      case 23: return dc.ymd_hms_ms();
      case 24: return dc.ymd_hms_us();
      case 25: return dc.ymd_hms_ns();
      default: return {};
    }
  }

  std::string compiled_;
  std::vector<uint8_t> used_tokens_;
};

} // namespace fmtlog::detail
