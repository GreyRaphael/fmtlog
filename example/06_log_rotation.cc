// Example 06: Automatic log rotation (Size, Daily, and SizeAndDaily).

#include "fmtlog/fmtlog.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

static void print_dir_files(const std::filesystem::path& dir, const char* title) {
  std::vector<std::string> names;
  std::error_code ec;
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
    if (entry.is_regular_file(ec)) {
      names.push_back(fmt::format("{} ({} B)", entry.path().filename().string(),
                                  entry.file_size(ec)));
    }
  }
  std::sort(names.begin(), names.end());
  std::printf("=== %s ===\n", title);
  for (const auto& n : names) {
    std::printf("  %s\n", n.c_str());
  }
}

int main() {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::path base_dir = fs::temp_directory_path(ec) / "fmtlog_ex06_rotation";
  fs::remove_all(base_dir, ec);
  fs::create_directories(base_dir, ec);

  // 1. RotateMode::Size (keep active service.log + up to 2 archives: .1.log, .2.log)
  {
    fs::path dir1 = base_dir / "size_only";
    fs::create_directories(dir1, ec);
    fmtlog::init({
      .filename = (dir1 / "service.log").string().c_str(),
      .truncate = true,
      .level = fmtlog::Level::Info,
      .rotate = {
        .mode = fmtlog::RotateMode::Size,
        .max_file_size = 256,
        .max_files = 2,
      },
    });
    for (int i = 0; i < 12; ++i) {
      fmtlog::info("size rotation event seq={:02d} payload=0123456789abcdef0123456789", i);
      fmtlog::flush();
    }
    fmtlog::shutdown();
    print_dir_files(dir1, "1. RotateMode::Size (max_file_size=256, max_files=2)");
  }

  // 2. RotateMode::Daily (active path: app.YYYY-MM-DD.log, rotates automatically at midnight)
  {
    fs::path dir2 = base_dir / "daily";
    fs::create_directories(dir2, ec);
    fmtlog::init({
      .filename = (dir2 / "app.log").string().c_str(),
      .truncate = true,
      .level = fmtlog::Level::Info,
      .rotate = {
        .mode = fmtlog::RotateMode::Daily,
        .max_files = 7,
      },
    });
    fmtlog::info("daily log record");
    fmtlog::shutdown();
    print_dir_files(dir2, "2. RotateMode::Daily (app.YYYY-MM-DD.log, retain 7 archives)");
  }

  // 3. RotateMode::SizeAndDaily (daily filename + size cap within same day)
  {
    fs::path dir3 = base_dir / "size_and_daily";
    fs::create_directories(dir3, ec);
    fmtlog::init({
      .filename = (dir3 / "gateway.log").string().c_str(),
      .truncate = true,
      .level = fmtlog::Level::Info,
      .rotate = {
        .mode = fmtlog::RotateMode::SizeAndDaily,
        .max_file_size = 256,
        .max_files = 3,
      },
    });
    for (int i = 0; i < 12; ++i) {
      fmtlog::info("size+daily event seq={:02d} payload=0123456789abcdef0123456789", i);
      fmtlog::flush();
    }
    fmtlog::shutdown();
    print_dir_files(dir3, "3. RotateMode::SizeAndDaily (max_file_size=256, max_files=3)");
  }

  fs::remove_all(base_dir, ec);
  return 0;
}
