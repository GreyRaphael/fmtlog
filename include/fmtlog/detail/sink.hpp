#pragma once

#include "fmtlog/config.hpp"
#include "fmtlog/detail/clock.hpp"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace fmtlog::detail {

class FileSink
{
public:
  FileSink() = default;

  ~FileSink() { close(); }

  FileSink(const FileSink&) = delete;
  FileSink& operator=(const FileSink&) = delete;

  static std::FILE* open_file_checked(const char* filename, bool truncate) {
    if (filename == nullptr) {
      throw std::invalid_argument("fmtlog: log filename cannot be null");
    }
    std::FILE* fp = open_file_raw(filename, truncate);
    if (fp == nullptr) {
      throw std::system_error(errno, std::generic_category(),
                              fmt::format("fmtlog: unable to open file '{}'", filename));
    }
    return fp;
  }

  void open_path(const char* filename, bool truncate, const RotateConfig& rotate,
                 MemoryBuffer& pending_buf, uint64_t& write_errors,
                 int32_t initial_ymd_key = 0) {
    if (filename == nullptr) {
      throw std::invalid_argument("fmtlog: log filename cannot be null");
    }
    flush(pending_buf, write_errors);
    close_handle();
    clear_path_metadata();

    std::filesystem::path p(filename);
    base_dir_ = p.parent_path();
    base_stem_ = p.stem().string();
    base_ext_ = p.extension().string();
    base_raw_path_ = filename;
    has_base_path_ = true;
    rotate_ = rotate;
    size_index_ = 0;
    daily_index_ = 0;

    if (is_daily_mode()) {
      current_ymd_key_ = (initial_ymd_key > 0) ? initial_ymd_key : current_local_ymd_key();
      active_path_ = make_dated_path(current_ymd_key_);
    }
    else {
      current_ymd_key_ = 0;
      active_path_ = base_raw_path_;
    }

    std::FILE* fp = open_file_checked(active_path_.c_str(), truncate);
    attach_handle(fp, true);
  }

  void set_file(std::FILE* fp, bool manage, MemoryBuffer& pending_buf, uint64_t& write_errors) {
    flush(pending_buf, write_errors);
    close_handle();
    clear_path_metadata();
    rotate_ = RotateConfig{};
    attach_handle(fp, manage);
  }

  void set_rotate(const RotateConfig& rotate, MemoryBuffer& pending_buf,
                  uint64_t& write_errors, int32_t current_ymd_key = 0) {
    bool was_daily = is_daily_mode();
    rotate_ = rotate;
    if (!has_base_path_ || fp_ == nullptr) {
      return;
    }
    bool now_daily = is_daily_mode();
    if (now_daily && !was_daily) {
      int32_t ymd = (current_ymd_key > 0) ? current_ymd_key : current_local_ymd_key();
      std::string next_path = make_dated_path(ymd);
      if (next_path != active_path_) {
        flush(pending_buf, write_errors);
        close_handle();
        current_ymd_key_ = ymd;
        daily_index_ = 0;
        active_path_ = std::move(next_path);
        attach_handle(open_file_checked(active_path_.c_str(), false), true);
      }
    }
    else if (!now_daily && was_daily && active_path_ != base_raw_path_) {
      flush(pending_buf, write_errors);
      close_handle();
      current_ymd_key_ = 0;
      active_path_ = base_raw_path_;
      attach_handle(open_file_checked(active_path_.c_str(), false), true);
    }
  }

  FMTLOG_ALWAYS_INLINE bool needs_daily_rotate(int32_t ymd_key) const noexcept {
    return is_daily_mode() && ymd_key > current_ymd_key_ && fp_ != nullptr;
  }

  void rotate_daily(int32_t ymd_key, MemoryBuffer& pending_buf, uint64_t& write_errors) noexcept {
    if (!needs_daily_rotate(ymd_key)) return;
    try {
      flush(pending_buf, write_errors);
      close_handle();
      current_ymd_key_ = ymd_key;
      daily_index_ = 0;
      active_path_ = make_dated_path(ymd_key);
      std::FILE* fp = open_file_raw(active_path_.c_str(), false);
      if (fp == nullptr) {
        ++write_errors;
        return;
      }
      attach_handle(fp, true);
      prune_dated_archives();
    }
    catch (...) {
      ++write_errors;
    }
  }

  FMTLOG_ALWAYS_INLINE bool needs_size_rotate(std::size_t pending_bytes) const noexcept {
    return (rotate_.mode == RotateMode::Size || rotate_.mode == RotateMode::SizeAndDaily) &&
           rotate_.max_file_size > 0 && has_base_path_ && fp_ != nullptr &&
           (fpos_ + pending_bytes >= rotate_.max_file_size);
  }

  void rotate_size(MemoryBuffer& pending_buf, uint64_t& write_errors) noexcept {
    if (!needs_size_rotate(pending_buf.size())) return;
    try {
      flush(pending_buf, write_errors);
      if (fpos_ < rotate_.max_file_size) return;
      close_handle();

      std::error_code ec;
      if (rotate_.mode == RotateMode::SizeAndDaily) {
        std::string date_prefix = make_date_stem(current_ymd_key_);
        std::string archive = next_indexed_path(date_prefix, daily_index_);
        std::filesystem::remove(archive, ec);
        std::filesystem::rename(active_path_, archive, ec);
        if (ec) ++write_errors;
      }
      else if (rotate_.max_files > 0) {
        std::string oldest = make_indexed_path(base_stem_, rotate_.max_files);
        std::filesystem::remove(oldest, ec);
        for (uint32_t k = rotate_.max_files; k > 1; --k) {
          std::string src = make_indexed_path(base_stem_, k - 1);
          std::string dst = make_indexed_path(base_stem_, k);
          if (std::filesystem::exists(src, ec)) {
            std::filesystem::remove(dst, ec);
            std::filesystem::rename(src, dst, ec);
            if (ec) ++write_errors;
          }
        }
        std::string dst1 = make_indexed_path(base_stem_, 1);
        std::filesystem::remove(dst1, ec);
        std::filesystem::rename(active_path_, dst1, ec);
        if (ec) ++write_errors;
      }
      else {
        std::string archive = next_indexed_path(base_stem_, size_index_);
        std::filesystem::remove(archive, ec);
        std::filesystem::rename(active_path_, archive, ec);
        if (ec) ++write_errors;
      }

      std::FILE* fp = open_file_raw(active_path_.c_str(), true);
      if (fp == nullptr) {
        ++write_errors;
        return;
      }
      attach_handle(fp, true);
      if (rotate_.mode == RotateMode::SizeAndDaily) {
        prune_dated_archives();
      }
    }
    catch (...) {
      ++write_errors;
    }
  }

  void flush(MemoryBuffer& buf, uint64_t& write_errors) noexcept {
    if (fp_ != nullptr && buf.size() > 0) {
      std::size_t written = std::fwrite(buf.data(), 1, buf.size(), fp_);
      if (written != buf.size()) {
        ++write_errors;
      }
      if (!manage_) {
        if (std::fflush(fp_) != 0) {
          ++write_errors;
        }
      }
      else {
        fpos_ += written;
      }
    }
    buf.clear();
    next_flush_time_ns_ = (std::numeric_limits<int64_t>::max)();
  }

  void close(MemoryBuffer& buf, uint64_t& write_errors) noexcept {
    if (buf.size() > 0) {
      flush(buf, write_errors);
    }
    close_handle();
  }

  void close() noexcept {
    close_handle();
    next_flush_time_ns_ = (std::numeric_limits<int64_t>::max)();
  }

  std::size_t file_pos() const noexcept { return fpos_; }
  bool is_managed() const noexcept { return manage_; }
  std::FILE* handle() const noexcept { return fp_; }
  const std::string& active_path() const noexcept { return active_path_; }
  const RotateConfig& rotate_config() const noexcept { return rotate_; }

  int64_t flush_delay_ns{3'000'000'000LL};
  uint32_t flush_buf_size{8 * 1024};
  Level flush_log_level{Level::Off};
  int64_t next_flush_time_ns_{(std::numeric_limits<int64_t>::max)()};

private:
  static std::FILE* open_file_raw(const char* filename, bool truncate) noexcept {
    if (filename == nullptr) return nullptr;
#ifdef _MSC_VER
    std::FILE* fp = nullptr;
    if (::fopen_s(&fp, filename, truncate ? "wb" : "ab") != 0) {
      return nullptr;
    }
    return fp;
#else
    return std::fopen(filename, truncate ? "wb" : "ab");
#endif
  }

  static int32_t current_local_ymd_key() noexcept {
    return local_ymd_key(std::time(nullptr));
  }

  bool is_daily_mode() const noexcept {
    return rotate_.mode == RotateMode::Daily || rotate_.mode == RotateMode::SizeAndDaily;
  }

  void attach_handle(std::FILE* fp, bool manage) noexcept {
    if (fp == nullptr) {
      fp_ = nullptr;
      manage_ = false;
      fpos_ = 0;
      return;
    }
    if (manage) {
      (void)std::setvbuf(fp, nullptr, _IONBF, 0);
      long pos = std::ftell(fp);
      fpos_ = (pos >= 0) ? static_cast<std::size_t>(pos) : 0;
    }
    else {
      fpos_ = 0;
    }
    fp_ = fp;
    manage_ = manage;
  }

  void close_handle() noexcept {
    if (manage_ && fp_ != nullptr) {
      std::fclose(fp_);
    }
    fp_ = nullptr;
    manage_ = false;
    fpos_ = 0;
  }

  void clear_path_metadata() noexcept {
    base_dir_.clear();
    base_stem_.clear();
    base_ext_.clear();
    base_raw_path_.clear();
    active_path_.clear();
    has_base_path_ = false;
    current_ymd_key_ = 0;
    size_index_ = 0;
    daily_index_ = 0;
  }

  std::string join_base_dir(const std::string& filename) const {
    if (base_dir_.empty()) return filename;
    return (base_dir_ / filename).string();
  }

  std::string make_date_stem(int32_t ymd_key) const {
    int y = ymd_key / 10000;
    int m = (ymd_key / 100) % 100;
    int d = ymd_key % 100;
    return fmt::format("{}.{:04d}-{:02d}-{:02d}", base_stem_, y, m, d);
  }

  std::string make_dated_path(int32_t ymd_key) const {
    return join_base_dir(fmt::format("{}{}", make_date_stem(ymd_key), base_ext_));
  }

  std::string make_indexed_path(std::string_view stem_prefix, uint32_t index) const {
    return join_base_dir(fmt::format("{}.{}{}", stem_prefix, index, base_ext_));
  }

  std::string next_indexed_path(std::string_view stem_prefix, uint32_t& counter) const {
    std::error_code ec;
    while (true) {
      ++counter;
      std::string candidate = make_indexed_path(stem_prefix, counter);
      if (!std::filesystem::exists(candidate, ec)) {
        return candidate;
      }
    }
  }

  static bool is_digits(std::string_view sv) noexcept {
    if (sv.empty()) return false;
    for (char ch : sv) {
      if (ch < '0' || ch > '9') return false;
    }
    return true;
  }

  static bool parse_date_archive_key(std::string_view mid, std::string_view& date_out,
                                     uint32_t& sub_idx_out) noexcept {
    // Expected: YYYY-MM-DD or YYYY-MM-DD.<digits>
    if (mid.size() < 10) return false;
    std::string_view date = mid.substr(0, 10);
    if (!is_digits(date.substr(0, 4)) || date[4] != '-' || !is_digits(date.substr(5, 2)) ||
        date[7] != '-' || !is_digits(date.substr(8, 2))) {
      return false;
    }
    date_out = date;
    if (mid.size() == 10) {
      // Un-suffixed dated file is the final chunk of that day (newer than .1, .2, ...).
      sub_idx_out = (std::numeric_limits<uint32_t>::max)();
      return true;
    }
    if (mid[10] != '.' || !is_digits(mid.substr(11))) return false;
    uint32_t val = 0;
    for (char ch : mid.substr(11)) {
      val = val * 10 + static_cast<uint32_t>(ch - '0');
    }
    sub_idx_out = val;
    return true;
  }

  void prune_dated_archives() const {
    if (rotate_.max_files == 0 || !has_base_path_) return;
    struct ArchiveEntry
    {
      std::string date;
      uint32_t sub_idx;
      std::filesystem::path path;
    };

    std::vector<ArchiveEntry> archives;
    std::error_code ec;
    std::filesystem::path dir = base_dir_.empty() ? std::filesystem::path(".") : base_dir_;
    std::string active_name = std::filesystem::path(active_path_).filename().string();
    std::string prefix = base_stem_ + ".";

    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
      if (!entry.is_regular_file(ec)) continue;
      std::string fname = entry.path().filename().string();
      if (fname == active_name) continue;
      if (fname.size() < prefix.size() + 10 + base_ext_.size()) continue;
      if (fname.compare(0, prefix.size(), prefix) != 0) continue;
      if (!base_ext_.empty() &&
          fname.compare(fname.size() - base_ext_.size(), base_ext_.size(), base_ext_) != 0) {
        continue;
      }

      std::string_view mid(fname.data() + prefix.size(),
                           fname.size() - prefix.size() - base_ext_.size());
      std::string_view date_sv;
      uint32_t sub_idx = 0;
      if (!parse_date_archive_key(mid, date_sv, sub_idx)) continue;
      archives.push_back(ArchiveEntry{std::string(date_sv), sub_idx, entry.path()});
    }

    if (archives.size() <= rotate_.max_files) return;
    std::sort(archives.begin(), archives.end(), [](const ArchiveEntry& a, const ArchiveEntry& b) {
      if (a.date != b.date) return a.date < b.date;
      return a.sub_idx < b.sub_idx;
    });
    std::size_t to_remove = archives.size() - rotate_.max_files;
    for (std::size_t i = 0; i < to_remove; ++i) {
      std::filesystem::remove(archives[i].path, ec);
    }
  }

  std::FILE* fp_{nullptr};
  bool manage_{false};
  std::size_t fpos_{0};

  RotateConfig rotate_{};
  bool has_base_path_{false};
  std::filesystem::path base_dir_;
  std::string base_stem_;
  std::string base_ext_;
  std::string base_raw_path_;
  std::string active_path_;
  int32_t current_ymd_key_{0};
  uint32_t size_index_{0};
  uint32_t daily_index_{0};
};

} // namespace fmtlog::detail
