# fmtlog (C++20 Header-Only Edition)

面向极低延迟与高并发场景重构的 **C++20 纯 Header-Only 异步日志库**，深度适配并默认内置 header-only 模式的 [**{fmt} 12.2.1**](https://github.com/fmtlib/fmt)。

在保留原始 fmtlog 核心性能基因（Per-Thread SPSC 无锁队列 + 静态元信息分离 + TSC 纳秒计时 + 最小堆全局时序归并）的基础上，彻底使用现代 C++20 重写，消除了原有实现中的并发数据竞争、弱内存序风险、未对齐/别名 UB 与边界缺陷，并提供零宏现代 C++20 API 与结构化配置入口。

---

## 核心特性

* **纯 Header-Only 模块化架构**：基于 C++20 `inline` / `consteval` 机制天然 ODR 安全，默认以 `FMT_HEADER_ONLY=1` 集成 `{fmt} 12.2.1`，无需单独编译库文件即可开箱即用。
* **C++20 现代易用 API + 极限性能宏双模式**：
  * **零宏接口**：`fmtlog::info(...)` / `fmtlog::debug(...)` / `fmtlog::warn(...)` / `fmtlog::error(...)`，借助 `consteval` 与 `std::source_location` 自动捕获文件/行号/函数名并执行编译期格式串检查；配合 `{fmt} 12.2.1` C++20 字面量 `"..."_cf`（或 `fmtlog::compile("..."_cf)`）可直接启用编译期格式串展开。
  * **极限宏接口**：`FMTLOG_INFO(...)` / `logi(...)` 默认自动集成 `FMT_COMPILE` 编译期格式化后端，兼顾 ~6.7 ns 前端延迟与超 600 万条/秒后台渲染吞吐。
* **强内存模型与高并发安全**：
  * SPSC 队列全部采用 `std::atomic` / `std::atomic_ref` + `acquire`/`release` 内存序与缓存行对齐隔离，x86-64 与 ARM64 均内存安全。
  * `TSCNS` 采用标准 C++20 原子 Seqlock；后台轮询线程基于 `std::jthread` + `std::stop_token` + `std::condition_variable_any`，停止即刻唤醒刷盘。
  * 动态配置接口（切换文件、修改 Header Pattern、注册回调、修改线程名）均线程安全，同时保持前端日志热路径完全无锁。
* **完备的边界安全与可观测性**：
  * 长度前缀编解码（支持含 `\0` 的二进制 `std::string`/`std::string_view`）、全类型对齐安全构造与析构、安全处理 `const void*`/`const char*`/`nullptr`/空智能指针。
  * `FMTLOG_BLOCK=1` 超队列上限单条消息安全降级丢弃（不死锁），支持 `fmtlog::stats()` 实时查询 `logged` / `dropped` / `write_errors`。

---

## 30 秒快速上手

```cpp
#include "fmtlog/fmtlog.hpp"

int main() {
  using namespace std::chrono_literals;
  using namespace fmt::literals;

  // 一行式初始化（支持 C++20 指定初始化器）
  fmtlog::init({
    .filename = "app.log",
    .truncate = true,
    .level = fmtlog::Level::Debug,
    .flush_on = fmtlog::Level::Error,
    .poll_interval = 1ms,
    .auto_start = true,
  });

  fmtlog::set_thread_name("main");

  // 1. 现代零宏 C++20 API（自动编译期检查 + 捕获 source_location）
  fmtlog::debug("server starting on port {}", 8080);
  fmtlog::info("hello {}", "fmtlog 2.0");
  fmtlog::warn("latency high: {:.2f} ms", 12.34);
  fmtlog::error("unexpected code: {}", -1);

  // 1b. 零宏 + FMT_COMPILE 编译期格式串加速（可选传入 fmtlog::compile(...) 保留位置）
  fmtlog::info("compiled cf fast path: {}"_cf, 2026);
  fmtlog::info(fmtlog::compile("compiled with location: {}"_cf), "ok");

  // 2. 极限低延迟宏 API（自动启用 FMT_COMPILE 编译期格式化）
  logi("fast macro path: {}", 42);
  logil(1s, "rate-limited at most once per second");
  logio("one-shot log without static site entry");

  // 3. 查询运行时统计并优雅退出（自动刷盘并等待后台线程结束）
  fmtlog::flush();
  auto st = fmtlog::stats();
  fmtlog::info("stats logged={} dropped={} errors={}", st.logged, st.dropped, st.write_errors);
  fmtlog::shutdown();
  return 0;
}
```

---

## 场景示例（`example/`）

仓库在 [example/](example/) 目录提供了 6 个可直接编译运行的场景示例（默认随顶层构建一起生成）：

| 示例 | 涵盖场景 |
| :--- | :--- |
| [01_quickstart.cc](example/01_quickstart.cc) | 基础配置初始化、零宏 API 与宏 API 输出到控制台、刷盘统计与退出 |
| [02_formatting_and_types.cc](example/02_formatting_and_types.cc) | 命名参数、`<fmt/ranges.h>` 容器、自定义 `fmt::formatter`、延迟指针/智能指针与空指针安全、含 `\0` 二进制串、`_cf` / `compile()` |
| [03_multithread_and_polling.cc](example/03_multithread_and_polling.cc) | 后台自动轮询、自定义 Header Pattern（含 `{fn}`）、多线程命名、频率限流 `log_limit`/`logil` 与单次日志 |
| [04_callbacks_and_monitoring.cc](example/04_callbacks_and_monitoring.cc) | 带状态上下文的 `LogCallback`（无全局变量对接 Prometheus 指标收集器）、队列满监控、运行期切文件与动态调级 |
| [05_header_pattern.cc](example/05_header_pattern.cc) | 通过 `set_header_pattern()` 动态切换多种日志头格式（默认 / 微秒+函数名 / 星期月份 / 纳秒+全路径 / 结构化键值 / 纯消息体） |
| [06_log_rotation.cc](example/06_log_rotation.cc) | 自动日志轮转：`RotateMode::Size`（按大小与保留份数）、`RotateMode::Daily`（按天后缀）与 `RotateMode::SizeAndDaily` 混合模式 |

运行方式：

```bash
./build.sh
./.build/example/01_quickstart
./.build/example/02_formatting_and_types
./.build/example/03_multithread_and_polling
./.build/example/04_callbacks_and_monitoring
./.build/example/05_header_pattern
./.build/example/06_log_rotation
```

---

## 构建与集成

### 要求

* **C++20 编译器**：GCC >= 11 / Clang >= 14 / Apple Clang（Xcode 14+）/ MSVC 2022+（支持 Linux / macOS / Windows）
* **CMake >= 3.16**

### 本地构建与测试

```bash
git clone --recursive https://github.com/GreyRaphael/fmtlog.git
cd fmtlog
./build.sh
```

常用 CMake 选项：

| 选项 | 默认值 | 说明 |
| :--- | :---: | :--- |
| `FMTLOG_BUILD_TESTS` | 顶层构建 `ON` | 构建 `test/` 中的 5 组 CTest 单元测试 |
| `FMTLOG_BUILD_EXAMPLES` | 顶层构建 `ON` | 构建 `example/` 中的 6 个场景示例 |
| `FMTLOG_BUILD_BENCH` | 顶层构建 `ON` | 构建 `bench/` 性能基准测试程序 |
| `FMTLOG_USE_HEADER_ONLY_FMT` | `ON` | 默认 header-only `{fmt}`；设为 `OFF` 改用编译版 `fmt::fmt` |
| `FMTLOG_USE_EXTERNAL_FMT` | `OFF` | 设为 `ON` 时通过 `find_package(fmt 12.2.1)` 查找外部安装包 |

### CMake `add_subdirectory` / `FetchContent` 集成

```cmake
add_subdirectory(fmtlog)
target_link_libraries(your_app PRIVATE fmtlog::fmtlog)
```

默认按 header-only `{fmt}` 链接（`fmt` 子目录以 `EXCLUDE_FROM_ALL` 挂载，不会额外编译 `libfmt.a`）。如需复用系统 `{fmt}` 或切换编译链接模式，可开启 `-DFMTLOG_USE_EXTERNAL_FMT=ON` 或 `-DFMTLOG_USE_HEADER_ONLY_FMT=OFF`。

### 零 CMake 直接编译

无需任何 CMake 配置，只需添加 `include` 与 `fmt/include` 路径并开启 `-std=c++20`：

```bash
g++ -std=c++20 -O3 -Iinclude -Ifmt/include your_app.cc -pthread -o your_app
```

### 拷贝头文件到第三方项目（`third_party/`）集成

若希望直接将本库头文件拷贝至业务项目的 `third_party/` 目录免子模块集成，推荐目录结构如下：

```text
your_project/
├── include/
├── src/
└── third_party/
    ├── fmtlog/             # 复制自本仓库 include/fmtlog/
    │   ├── detail/
    │   └── fmtlog.hpp ...
    └── fmt/                # 复制自 fmt 12.2.1 include/fmt/
        ├── base.h
        ├── compile.h
        ├── format.h
        ├── format-inl.h
        └── ...
```

**使用注意（3 条必看）**：
1. **头文件搜索路径必须包含 `third_party`**（因为内部统一以 `#include "fmtlog/..."` 与 `#include <fmt/format.h>` 引入）：
   * **CMake**：
     ```cmake
     find_package(Threads REQUIRED)
     target_include_directories(your_app PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
     target_compile_features(your_app PRIVATE cxx_std_20)
     target_link_libraries(your_app PRIVATE Threads::Threads)
     ```
   * **命令行直编**：
     ```bash
     g++ -std=c++20 -O3 -Iinclude -Ithird_party src/main.cc -pthread -o your_app
     ```
2. **业务代码直接包含入口头 `#include "fmtlog/fmtlog.hpp"`**：切勿在未配置 `-Ithird_party` 时直接 `#include "third_party/fmtlog/fmtlog.hpp"`，否则内部头文件与 `<fmt/...>` 会找不到路径。
3. **`third_party/fmt/` 完整性**：header-only 默认模式需要 `base.h`、`format.h`、`format-inl.h` 与 `compile.h`；若仅拷贝了基础头未包含 `compile.h`，编译前定义 `-DFMTLOG_DISABLE_COMPILE` 即可正常使用。

---

## 格式化与进阶用法

完全继承 `{fmt} 12.2.1` 语法（位置参数、动态精度、`fmt/ranges.h`、命名参数与自定义 `fmt::formatter`）：

```cpp
#include "fmtlog/fmtlog.hpp"
#include <fmt/ranges.h>
using namespace fmt::literals;

// 命名参数 & 编译期检查
fmtlog::info("Hello, {name}! answer={num}", "name"_a = "World", "num"_a = 42);

// 零拷贝延迟解引用（原始指针、std::shared_ptr、std::unique_ptr；空指针安全输出 "(null)"）
int x = 1;
auto sp = std::make_shared<int>(2);
fmtlog::info("deferred: ptr={}, sptr={}", &x, sp);
x = 100;
*sp = 200;
fmtlog::flush(); // 输出: deferred: ptr=100, sptr=200

// 自定义类型 formatter（fmt 12 要求 format 成员函数为 const）
enum class Color { Red, Green, Blue };
template <>
struct fmt::formatter<Color> : formatter<string_view> {
  template <typename FormatContext>
  auto format(Color c, FormatContext& ctx) const {
    string_view name = (c == Color::Red) ? "red" : (c == Color::Green ? "green" : "blue");
    return formatter<string_view>::format(name, ctx);
  }
};
```

---

## Header Pattern 占位符

通过 `Config::header_pattern` 或 `fmtlog::set_header_pattern(...)` 自定义日志头格式，默认值为 `"{HMSf} {s:<16} {l}[{t:<6}] "`：

| 占位符 | 含义 | 示例 |
| :--- | :--- | :--- |
| `{l}` | 日志级别 | `INF` |
| `{s}` | 文件名与行号 | `main.cc:42` |
| `{g}` | 完整路径与行号 | `/app/src/main.cc:42` |
| `{fn}` | 函数名（C++20 `source_location::function_name`） | `main` |
| `{t}` | 线程名（默认 TID，可通过 `set_thread_name` 修改） | `worker_0` |
| `{a}` / `{b}` | 星期 / 月份缩写 | `Fri` / `Nov` |
| `{Y}` / `{C}` / `{m}` / `{d}` | 四位年 / 两位年 / 月 / 日 | `2026` / `26` / `11` / `27` |
| `{H}` / `{M}` / `{S}` | 时 / 分 / 秒 | `12` / `30` / `45` |
| `{e}` / `{f}` / `{F}` | 毫秒 / 微秒 / 纳秒 | `123` / `123456` / `123456789` |
| `{Ymd}` | 年-月-日 | `2026-11-27` |
| `{HMS}` / `{HMSe}` / `{HMSf}` / `{HMSF}` | 时分秒（无小数 / 毫秒 / 微秒 / 纳秒） | `12:30:45.123456` |
| `{YmdHMS}` / `{YmdHMSe}` / `{YmdHMSf}` / `{YmdHMSF}` | 完整日期时间组合 | `2026-11-27 12:30:45.123456` |

> 提示：优先使用 `{YmdHMSf}` 等合并占位符，可显著减少格式化开销。

---

## 回调、日志轮转与可观测性

### 带状态上下文的回调（接入 Prometheus 等系统）

通过 `Config::callback_user_data` 或 `fmtlog::set_callback(cb, min_level, user_data)` 可将自定义收集器/对象指针直接传给回调（零全局状态）：

```cpp
struct PromMetrics { /* atomic counters ... */ };

static void on_log(const fmtlog::RecordView& rec, void* user_data) {
  auto* prom = static_cast<PromMetrics*>(user_data);
  // rec.timestamp_ns, rec.level, rec.location, rec.base_pos, rec.function,
  // rec.thread_name, rec.message, rec.body_pos, rec.file_pos
}

PromMetrics metrics;
fmtlog::set_callback(on_log, fmtlog::Level::Info, &metrics);

fmtlog::Stats st = fmtlog::stats();
// st.logged       已成功格式化处理的日志条数
// st.dropped      因队列满或超大消息丢弃的条数
// st.write_errors 文件写入、刷新或轮转失败次数
```

### 自动日志轮转（按大小 / 按天 / 混合）

通过 `Config::rotate`、`fmtlog::set_log_file(..., rotate)` 或 `fmtlog::set_rotate(...)` 开启自动轮转：

```cpp
fmtlog::init({
  .filename = "logs/app.log",
  .level = fmtlog::Level::Info,
  .rotate = {
    .mode = fmtlog::RotateMode::SizeAndDaily, // 支持 None / Size / Daily / SizeAndDaily
    .max_file_size = 100ULL * 1024 * 1024,    // Size / SizeAndDaily 单文件上限
    .max_files = 14,                          // 保留的历史归档数量（0 = 不限制）
  },
});
```

* **`RotateMode::Size`**：写入 `app.log`，达到上限后自动滚动为 `app.1.log`、`app.2.log` …。
* **`RotateMode::Daily`**：按本地日历自动写入 `app.YYYY-MM-DD.log`，跨零点自动切分新文件。
* **`RotateMode::SizeAndDaily`**：每天独立使用 `app.YYYY-MM-DD.log`，同日超大小时切分为 `app.YYYY-MM-DD.1.log` …。

---

## 编译期配置宏

在 `#include "fmtlog/fmtlog.hpp"` 之前定义（或通过 CMake `target_compile_definitions` 传入）：

| 宏 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `FMTLOG_QUEUE_SIZE` | `1u << 20` (1 MB) | 每线程 SPSC 环形队列大小（最小 4096 字节） |
| `FMTLOG_BLOCK` | `0` | `0`：队列满时丢弃并计入 `stats().dropped`；`1`：队列满时自旋让出 CPU 阻塞等待（保证零丢日志；单条超过队列上限仍安全降级丢弃以防死锁） |
| `FMTLOG_ACTIVE_LEVEL` | `FMTLOG_LEVEL_DEBUG` | 编译期裁剪低于该级别的宏日志（`FMTLOG_LEVEL_DEBUG` .. `FMTLOG_LEVEL_OFF`） |
| `FMTLOG_NO_CHECK_LEVEL` | 未定义 | 定义后关闭运行期级别判断，可进一步压榨极致热路径性能 |
| `FMTLOG_NO_SHORT_MACROS` | 未定义 | 定义后禁用 `logd`/`logi`/`logw`/`loge` 等短宏，避免污染业务标识符 |
| `FMTLOG_DISABLE_COMPILE` | 未定义 | 定义后关闭默认 `fmt/compile.h` 后端编译展开，减小目标文件体积并缩短编译时间 |
| `FMTLOG_USE_COMPILED_FMT` | 未定义 | 定义后取消默认 `FMT_HEADER_ONLY=1`，改用编译版 `{fmt}` |

---

## 性能基准

在 Linux x86-64（Intel Xeon Gold 6242R @ 3.10GHz）、GCC 11.2.1 `-O3` 下，对 **原版 (`308b231` + fmt 11.1.3)**、**重构初版 (`e04db7e` + fmt 12.2.1)** 与 **当前优化版 (`HEAD` + fmt 12.2.1 `FMT_COMPILE`)** 进行同口径三方 A/B 实测（源码见 [bench/bench.cc](bench/bench.cc)）：

| 场景 | 原版 (`308b231`) | 重构初版 (`e04db7e`) | 当前优化版 (`HEAD`) | 对比原版 |
| :--- | :---: | :---: | :---: | :---: |
| 前端延迟 `staticString` (`logi`) | 6.83 ns | 7.13 ns | **6.72 ns** | 持平微优 |
| 前端延迟 `singleInteger` (`logi`) | 6.77 ns | 7.39 ns | **6.77 ns** | 持平 |
| 前端延迟 `singleDouble` (`logi`) | 6.70 ns | 7.18 ns | **7.10 ns** | 基本持平 |
| 前端延迟 `stringAndInt` (`logi`) | 9.56 ns | 9.97 ns | **9.53 ns** | 持平微优 |
| 前端延迟 `logOnce` (`logio`) | 70.49 ns | 66.84 ns | **19.04 ns** | **快 3.70x** |
| 零宏 `_cf` 前端 (`singleInteger`) | — | — | **6.74 ns** | 与宏持平 |
| 零宏 `_cf` 前端 (`stringAndInt`) | — | — | **9.32 ns** | **零宏最快** |
| **单线程纯后端格式化** (`/dev/null`) | 2.48 M msg/s | 2.01 M msg/s | **6.35 M msg/s** | **2.56x**（较 `e04db7e` **3.16x**） |
| **4 线程全落盘 + 回调** (`FMTLOG_BLOCK=1`, 100万条) | 1.73 M msg/s (129.1 MB/s) | 1.88 M msg/s (144.0 MB/s) | **4.18–4.75 M msg/s** (311–354 MB/s) | **2.4x–2.7x** |

> 注：以上 `4.18–4.75 M msg/s` 测自内置 `fmtlog_mt_bench` 同批测试（`dropped = 0`、`write_errors = 0`）；在双路 80 核 NUMA 机器上线程跨节点冷调度时，`MT Macro` 独立首跑中位数为 `1.85 M msg/s`、`MT C++20` 为 `2.50 M msg/s`、`MT C++20 _cf` 为 `4.75 M msg/s`。

### 选型与调优 Tips

* **日常业务首选零宏接口**：`fmtlog::info("...", args...)`（~8.5–13 ns 前端，自动捕获 `source_location` 与编译期校验）。
* **热点路径或追求极高后端吞吐**：优先使用 `logi("...", args...)` / `FMTLOG_INFO(...)` 或零宏 `fmtlog::info("..."_cf, args...)`（前端 ~6.7 ns，后端走 `FMT_COMPILE` 直出，吞吐可达 ~4.2–6.3M msg/s）。
* **严格零丢日志场景**：开启 `-DFMTLOG_BLOCK=1`，并配合 `fmtlog::set_flush_buf_size(64 * 1024)` 增大写盘合并窗口。
* **控制大型项目编译耗时 / 二进制体积**：使用 `-DFMTLOG_DISABLE_COMPILE` 或 `-DFMTLOG_USE_HEADER_ONLY_FMT=OFF`。

---

## 目录结构

```text
fmtlog/
├── CMakeLists.txt              # 精简现代 CMake 配置（INTERFACE 目标 fmtlog::fmtlog）
├── include/fmtlog/
│   ├── config.hpp              # 全局宏配置、Level/Config/Stats/RecordView 类型定义
│   ├── api.hpp                 # C++20 零宏日志函数、生命周期与运行配置接口
│   ├── macros.hpp              # 高性能 __VA_OPT__ 宏接口与可选短宏别名
│   ├── fmtlog.hpp              # 统一门面头文件（仅聚合上述公开头文件）
│   └── detail/
│       ├── clock.hpp           # 原子 Seqlock TSCNS 与线程安全 DateCache
│       ├── spsc_queue.hpp      # std::atomic_ref 无锁变长 SPSC 环形队列
│       ├── codec.hpp           # C++20 Concepts 类型分发与对齐安全编解码引擎
│       ├── pattern.hpp         # 紧凑槽位 HeaderPattern 编译器与格式化器
│       ├── registry.hpp        # 日志站点注册表、TLS 调用点缓存与限流分块表
│       ├── sink.hpp            # 二进制模式 FILE* 写入器与刷盘策略
│       └── engine.hpp          # Construct-on-First-Use 核心引擎、最小堆归并、jthread 轮询
├── example/                    # 6 个可运行的多场景使用示例
├── test/                       # 5 组核心 CTest 回归测试（队列/时钟/编解码/轮转/API/并发/配置宏）
├── bench/                      # 延迟与多线程吞吐性能基准测试
└── .github/workflows/          # GitHub Actions 跨平台 CI（Linux/macOS/Windows）与 Tag 自动 Release
```
