#include "fmtlog/fmtlog.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

#define CHECK(expr)                                                                                \
  do {                                                                                             \
    if (!(expr)) {                                                                                 \
      std::fprintf(stderr, "CHECK failed: %s (%s:%d)\n", #expr, __FILE__, __LINE__);               \
      std::abort();                                                                                \
    }                                                                                              \
  } while (false)

struct CapturedRecord
{
  fmtlog::Level level;
  std::string location;
  std::string function;
  std::string thread_name;
  std::string full_msg;
  std::string body;
  std::size_t file_pos;
};

static std::vector<CapturedRecord>& captured() {
  static std::vector<CapturedRecord> vec;
  return vec;
}

static void on_record(const fmtlog::RecordView& rec) {
  captured().push_back(CapturedRecord{
    .level = rec.level,
    .location = std::string(rec.location.data(), rec.location.size()),
    .function = std::string(rec.function.data(), rec.function.size()),
    .thread_name = std::string(rec.thread_name.data(), rec.thread_name.size()),
    .full_msg = std::string(rec.message.data(), rec.message.size()),
    .body = std::string(rec.message.data() + rec.body_pos, rec.message.size() - rec.body_pos),
    .file_pos = rec.file_pos,
  });
}

static void helper_function_call() {
  fmtlog::info("from helper {}", 99);
}

int main() {
  using namespace std::chrono_literals;
  using namespace fmt::literals;

  const char* log_path = "/tmp/fmtlog_api_test.log";
  std::remove(log_path);

  fmtlog::init({
    .filename = log_path,
    .truncate = true,
    .level = fmtlog::Level::Debug,
    .flush_on = fmtlog::Level::Error,
    .header_pattern = "{YmdHMSf} {s} {l}[{t}] ({fn}) ",
    .flush_delay = 50ms,
    .callback = on_record,
    .callback_min_level = fmtlog::Level::Debug,
  });

  fmtlog::set_thread_name("main_t");
  fmtlog::preallocate();

  // Zero-macro C++20 API
  int val = 10;
  const void* vp = &val;
  auto sp = std::make_shared<int>(20);
  fmtlog::debug("dbg {} {} {} {}", val, &val, vp, sp);
  val = 77;
  *sp = 88;
  fmtlog::info("named {x} + {y}", "y"_a = 2, "x"_a = 1);
  fmtlog::warn("warn binary {}", std::string("a\0b", 3));
  fmtlog::error("err msg");
  helper_function_call();

  // Macro API + short macros
  logi("short macro {}", 123);
  FMTLOG_INFO("explicit macro {}", 456);
  FMTLOG_ONCE(fmtlog::Level::Warn, "once msg {}", 789);
  for (int i = 0; i < 10; ++i) {
    fmtlog::log_limit(1h, fmtlog::Level::Info, "zero-macro limited {}", i);
    logil(1h, "macro limited {}", i);
  }

  fmtlog::flush();

  auto& recs = captured();
  CHECK(recs.size() == 10);
  CHECK(recs[0].level == fmtlog::Level::Debug);
  CHECK(recs[0].thread_name == "main_t");
  // Value copy stayed 10, pointer &val became 77, shared_ptr became 88 before flush
  CHECK(recs[0].body.find("dbg 10 77 ") == 0);
  CHECK(recs[0].body.find(" 88") != std::string::npos);
  CHECK(recs[1].body == "named 1 + 2");
  CHECK(recs[2].body == std::string("warn binary a\0b", 15));
  CHECK(recs[3].level == fmtlog::Level::Error);
  CHECK(recs[4].function.find("helper_function_call") != std::string::npos);
  CHECK(recs[4].body == "from helper 99");
  CHECK(recs[5].body == "short macro 123");
  CHECK(recs[6].body == "explicit macro 456");
  CHECK(recs[7].level == fmtlog::Level::Warn);
  CHECK(recs[7].body == "once msg 789");
  CHECK(recs[8].body == "zero-macro limited 0");
  CHECK(recs[9].body == "macro limited 0");

  auto st = fmtlog::stats();
  CHECK(st.logged == 10);
  CHECK(st.dropped == 0);
  CHECK(st.write_errors == 0);

  // Verify file size matches last file_pos + last line + '\n'
  fmtlog::close_log_file();
  std::FILE* fp = std::fopen(log_path, "rb");
  CHECK(fp != nullptr);
  std::fseek(fp, 0, SEEK_END);
  long fsize = std::ftell(fp);
  std::fclose(fp);
  CHECK(static_cast<std::size_t>(fsize) == recs.back().file_pos + recs.back().full_msg.size() + 1);
  std::remove(log_path);

  std::printf("api_test passed\n");
  return 0;
}
