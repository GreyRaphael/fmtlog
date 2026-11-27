#pragma once

#include "fmtlog/config.hpp"
#include "fmtlog/detail/codec.hpp"

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <system_error>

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
    std::FILE* fp = std::fopen(filename, truncate ? "wb" : "ab");
    if (fp == nullptr) {
      throw std::system_error(errno, std::generic_category(),
                              fmt::format("fmtlog: unable to open file '{}'", filename));
    }
    return fp;
  }

  void set_file(std::FILE* fp, bool manage, MemoryBuffer& pending_buf, uint64_t& write_errors) {
    flush(pending_buf, write_errors);
    close_handle();
    if (fp == nullptr) {
      fp_ = nullptr;
      manage_ = false;
      fpos_ = 0;
      return;
    }
    if (manage) {
      std::setbuf(fp, nullptr);
      long pos = std::ftell(fp);
      fpos_ = (pos >= 0) ? static_cast<std::size_t>(pos) : 0;
    }
    else {
      fpos_ = 0;
    }
    fp_ = fp;
    manage_ = manage;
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

  int64_t flush_delay_ns{3'000'000'000LL};
  uint32_t flush_buf_size{8 * 1024};
  Level flush_log_level{Level::Off};
  int64_t next_flush_time_ns_{(std::numeric_limits<int64_t>::max)()};

private:
  void close_handle() noexcept {
    if (manage_ && fp_ != nullptr) {
      std::fclose(fp_);
    }
    fp_ = nullptr;
    manage_ = false;
    fpos_ = 0;
  }

  std::FILE* fp_{nullptr};
  bool manage_{false};
  std::size_t fpos_{0};
};

} // namespace fmtlog::detail
