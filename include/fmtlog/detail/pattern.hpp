#pragma once

#include "fmtlog/config.hpp"
#include "fmtlog/detail/clock.hpp"
#include "fmtlog/detail/codec.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace fmtlog::detail {

// Pre-compiled segment-based header formatter.
// Replaces runtime vformat_to & basic_format_arg construction with direct
// memory appends and padding fills while enforcing full {fmt} string spec syntax.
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

    std::vector<Segment> segs;
    std::string lits;
    lits.reserve(pattern.size());

    auto push_literal_char = [&](char ch) {
      if (!segs.empty() && segs.back().kind == Segment::Kind::Literal) {
        lits.push_back(ch);
        ++segs.back().lit_len;
      }
      else {
        uint32_t offset = static_cast<uint32_t>(lits.size());
        lits.push_back(ch);
        Segment s{};
        s.kind = Segment::Kind::Literal;
        s.lit_offset = offset;
        s.lit_len = 1;
        segs.push_back(s);
      }
    };

    const char* data = pattern.data();
    const std::size_t n = pattern.size();
    std::size_t i = 0;

    while (i < n) {
      char c = data[i];
      if (c == '}') {
        if (i + 1 < n && data[i + 1] == '}') {
          push_literal_char('}');
          i += 2;
        }
        else {
          fmt::report_error("unmatched '}' in header pattern");
        }
        continue;
      }
      if (c != '{') {
        push_literal_char(c);
        ++i;
        continue;
      }
      if (i + 1 >= n) {
        fmt::report_error("unclosed '{' in header pattern");
      }
      if (data[i + 1] == '{') {
        push_literal_char('{');
        i += 2;
        continue;
      }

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

      Segment seg{};
      seg.kind = Segment::Kind::Token;
      seg.token_id = static_cast<uint8_t>(token_id);

      if (i < n && data[i] == ':') {
        ++i;
        std::size_t spec_start = i;
        while (i < n && data[i] != '}') {
          if (data[i] == '{') {
            fmt::report_error("dynamic format specifiers not supported in header pattern");
          }
          ++i;
        }
        parse_spec(fmt::string_view(data + spec_start, i - spec_start), seg);
      }

      if (i >= n || data[i] != '}') {
        fmt::report_error("unclosed '{' in header pattern");
      }
      ++i;
      segs.push_back(seg);
    }

    segments_ = std::move(segs);
    literal_storage_ = std::move(lits);
  }

  FMTLOG_ALWAYS_INLINE void format(MemoryBuffer& out, const DateCache& dc, Level lv,
                                   fmt::string_view short_loc, fmt::string_view full_loc,
                                   fmt::string_view func, fmt::string_view thread_name) const {
    if (segments_.empty()) return;

    const char* lits = literal_storage_.data();
    for (const auto& seg : segments_) {
      if (seg.kind == Segment::Kind::Literal) {
        out.append(lits + seg.lit_offset, lits + seg.lit_offset + seg.lit_len);
        continue;
      }
      fmt::string_view sv =
        resolve_token(seg.token_id, dc, lv, short_loc, full_loc, func, thread_name);
      if (seg.has_precision && sv.size() > seg.precision) [[unlikely]] {
        sv = fmt::string_view(sv.data(), seg.precision);
      }
      if (sv.size() >= seg.width) [[likely]] {
        out.append(sv.data(), sv.data() + sv.size());
      }
      else {
        append_padded(out, sv, seg.width, seg.align, seg.fill);
      }
    }
  }

private:
  enum class Align : uint8_t
  {
    Left = 0,
    Right = 1,
    Center = 2,
  };

  struct Segment
  {
    enum class Kind : uint8_t
    {
      Literal = 0,
      Token = 1,
    };

    Kind kind{Kind::Literal};
    uint8_t token_id{0};
    Align align{Align::Left};
    char fill{' '};
    bool has_precision{false};
    uint16_t width{0};
    uint16_t precision{0};
    uint32_t lit_offset{0};
    uint32_t lit_len{0};
  };

  static bool is_align_char(char ch) noexcept { return ch == '<' || ch == '>' || ch == '^'; }

  static Align to_align(char ch) noexcept {
    if (ch == '>') return Align::Right;
    if (ch == '^') return Align::Center;
    return Align::Left;
  }

  static void parse_spec(fmt::string_view spec, Segment& seg) {
    std::size_t p = 0;
    const std::size_t len = spec.size();

    if (p + 1 < len && is_align_char(spec[p + 1])) {
      seg.fill = spec[p];
      seg.align = to_align(spec[p + 1]);
      p += 2;
    }
    else if (p < len && is_align_char(spec[p])) {
      seg.fill = ' ';
      seg.align = to_align(spec[p]);
      p += 1;
    }

    if (p < len && spec[p] >= '0' && spec[p] <= '9') {
      if (spec[p] == '0') {
        fmt::report_error("invalid format specifier in header pattern");
      }
      uint32_t w = 0;
      while (p < len && spec[p] >= '0' && spec[p] <= '9') {
        w = w * 10u + static_cast<uint32_t>(spec[p] - '0');
        if (w > 65535u) {
          fmt::report_error("width too large in header pattern");
        }
        ++p;
      }
      seg.width = static_cast<uint16_t>(w);
    }

    if (p < len && spec[p] == '.') {
      ++p;
      if (p >= len || spec[p] < '0' || spec[p] > '9') {
        fmt::report_error("invalid precision in header pattern");
      }
      uint32_t pr = 0;
      while (p < len && spec[p] >= '0' && spec[p] <= '9') {
        pr = pr * 10u + static_cast<uint32_t>(spec[p] - '0');
        if (pr > 65535u) {
          fmt::report_error("precision too large in header pattern");
        }
        ++p;
      }
      seg.precision = static_cast<uint16_t>(pr);
      seg.has_precision = true;
    }

    if (p < len && spec[p] == 's') {
      ++p;
    }

    if (p != len) {
      fmt::report_error("invalid format specifier in header pattern");
    }
  }

  static FMTLOG_ALWAYS_INLINE void append_fill(MemoryBuffer& out, std::size_t count, char fill) {
    if (count == 0) return;
    std::size_t cur = out.size();
    out.resize(cur + count);
    std::memset(out.data() + cur, static_cast<unsigned char>(fill), count);
  }

  static void append_padded(MemoryBuffer& out, fmt::string_view sv, std::size_t width, Align align,
                            char fill) {
    std::size_t pad = width - sv.size();
    switch (align) {
      case Align::Left:
        out.append(sv.data(), sv.data() + sv.size());
        append_fill(out, pad, fill);
        break;
      case Align::Right:
        append_fill(out, pad, fill);
        out.append(sv.data(), sv.data() + sv.size());
        break;
      case Align::Center: {
        std::size_t left = pad / 2;
        append_fill(out, left, fill);
        out.append(sv.data(), sv.data() + sv.size());
        append_fill(out, pad - left, fill);
        break;
      }
    }
  }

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

  std::vector<Segment> segments_;
  std::string literal_storage_;
};

} // namespace fmtlog::detail
