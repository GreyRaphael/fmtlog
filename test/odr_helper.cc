#include "odr_helper.hpp"
#include "fmtlog/fmtlog.hpp"

void odr_helper_log(int v) {
  fmtlog::info("odr cpp20 {}", v);
  logi("odr macro {}", v + 1);
}
