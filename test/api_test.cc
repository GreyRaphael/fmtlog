#include "fmtlog/fmtlog.hpp"
#include "test_util.hpp"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

void odr_helper_log(int v);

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

struct CaptureState
{
  std::vector<CapturedRecord> recs;
};

static void on_record(const fmtlog::RecordView& rec, void* user_data) {
  auto* state = static_cast<CaptureState*>(user_data);
  CHECK(state != nullptr);
  state->recs.push_back(CapturedRecord{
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
  namespace fs = std::filesystem;

  std::string log_path_str = fmtlog_temp_path("fmtlog_api_test.log");
  const char* log_path = log_path_str.c_str();
  std::remove(log_path);

  // Use local state via callback_user_data (zero global callback state).
  CaptureState state;

  fmtlog::init({
    .filename = log_path,
    .truncate = true,
    .level = fmtlog::Level::Debug,
    .flush_on = fmtlog::Level::Error,
    .header_pattern = "{YmdHMSf} {s} {l}[{t}] ({fn}) ",
    .flush_delay = 50ms,
    .callback = on_record,
    .callback_min_level = fmtlog::Level::Debug,
    .callback_user_data = &state,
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

  // Macro API + short macros + compiled C++20 _cf API
  logi("short macro {}", 123);
  FMTLOG_INFO("explicit macro {}", 456);
  FMTLOG_ONCE(fmtlog::Level::Warn, "once msg {}", 789);
  for (int i = 0; i < 10; ++i) {
    fmtlog::log_limit(1h, fmtlog::Level::Info, "zero-macro limited {}", i);
    logil(1h, "macro limited {}", i);
  }
#if FMTLOG_ENABLE_COMPILE
  fmtlog::info("compiled cf {} {:.2f}"_cf, 321, 1.5);
  fmtlog::info(fmtlog::compile("compiled loc {}"_cf), 654);
#else
  fmtlog::info("compiled cf {} {:.2f}", 321, 1.5);
  fmtlog::info("compiled loc {}", 654);
#endif
  logi("macro named {a} val={0:.2f}", 3.14159, "a"_a = "ok");
  logi("macro dyn {:.{}f}", 3.14159, 2);

  fmtlog::flush();

  auto& recs = state.recs;
  CHECK(recs.size() == 14);
  CHECK(recs[0].level == fmtlog::Level::Debug);
  CHECK(recs[0].thread_name == "main_t");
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
  CHECK(recs[10].body == "compiled cf 321 1.50");
  CHECK(recs[11].body == "compiled loc 654");
#if FMTLOG_ENABLE_COMPILE
  CHECK(recs[11].location.find("api_test.cc:") != std::string::npos);
#endif
  CHECK(recs[12].body == "macro named ok val=3.14");
  CHECK(recs[13].body == "macro dyn 3.14");

  auto st = fmtlog::stats();
  CHECK(st.logged == 14);
  CHECK(st.dropped == 0);
  CHECK(st.write_errors == 0);

  // Verify file size matches last file_pos + last line + '\n'
  fmtlog::close_log_file();
  CHECK(static_cast<std::size_t>(fs::file_size(log_path)) ==
        recs.back().file_pos + recs.back().full_msg.size() + 1);

  // Re-open with user_data via set_callback & multi-TU ODR check
  fmtlog::set_callback(on_record, fmtlog::Level::Debug, &state);
  std::size_t before_recs = recs.size();
  auto before_st = fmtlog::stats();
  odr_helper_log(10);
  fmtlog::info("main tu");
  fmtlog::flush();
  CHECK(recs.size() - before_recs == 3);
  CHECK(recs[before_recs].body == "odr cpp20 10");
  CHECK(recs[before_recs + 1].body == "odr macro 11");
  CHECK(recs[before_recs + 2].body == "main tu");
  CHECK(fmtlog::stats().logged - before_st.logged == 3);

  // Non-blocking overflow with null queue_full callback
  fmtlog::set_callback(nullptr);
  fmtlog::set_queue_full_callback(nullptr, nullptr);
  before_st = fmtlog::stats();
  std::string big(1000, 'X');
  for (int i = 0; i < 2000; ++i) {
    fmtlog::info("overflow {}", big);
  }
  fmtlog::flush();
  CHECK(fmtlog::stats().dropped > before_st.dropped);

  // Shutdown -> ignored log -> clean re-init lifecycle
  fmtlog::shutdown();
  fmtlog::info("should be ignored after shutdown");
  fmtlog::flush();

  // Regression test for poll_locked() residual buffer flush after sole worker exits,
  // plus end-to-end size rotation with RotateMode::Size.
  std::string rot_dir_str = fmtlog_temp_path("fmtlog_api_rot_test");
  fs::path rot_dir(rot_dir_str);
  std::error_code ec;
  fs::remove_all(rot_dir, ec);
  fs::create_directories(rot_dir, ec);
  fs::path rot_file = rot_dir / "api_rot.log";

  before_recs = recs.size();
  fmtlog::init({
    .filename = rot_file.string().c_str(),
    .truncate = true,
    .level = fmtlog::Level::Info,
    .flush_buf_size = 64 * 1024,
    .callback = on_record,
    .callback_min_level = fmtlog::Level::Info,
    .callback_user_data = &state,
    .rotate = {
      .mode = fmtlog::RotateMode::Size,
      .max_file_size = 120,
      .max_files = 2,
    },
  });

  {
    std::thread short_worker([]() { fmtlog::info("from exiting worker thread"); });
    short_worker.join();
  }
  // 1st poll: drains worker message into membuf_, leaves it unflushed if < flush_buf_size
  fmtlog::poll(false);
  // 2nd poll with force_flush=true after ThreadBuffer was already reclaimed (bg_thread_buffers_.empty())
  fmtlog::poll(true);
  CHECK(fs::file_size(rot_file) > 0);

  // Emit enough logs to rotate multiple times end-to-end
  for (int i = 0; i < 10; ++i) {
    fmtlog::info("rotation end-to-end record number {:02d} padding_payload_xyz", i);
    fmtlog::flush();
  }
  CHECK(fs::exists(rot_dir / "api_rot.1.log"));
  CHECK(fs::exists(rot_dir / "api_rot.2.log"));
  CHECK(!fs::exists(rot_dir / "api_rot.3.log"));
  CHECK(recs.size() - before_recs == 11);

  fmtlog::shutdown();
  fs::remove_all(rot_dir, ec);
  std::remove(log_path);

  std::printf("api_test passed\n");
  return 0;
}
