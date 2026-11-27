cmake_minimum_required(VERSION 3.16)
project(fmtlog VERSION 2.1.2 LANGUAGES CXX)

string(COMPARE EQUAL "${CMAKE_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}" FMTLOG_IS_TOP_LEVEL)

option(FMTLOG_BUILD_TESTS         "Build unit tests"                      ${FMTLOG_IS_TOP_LEVEL})
option(FMTLOG_BUILD_EXAMPLES      "Build usage examples"                  ${FMTLOG_IS_TOP_LEVEL})
option(FMTLOG_BUILD_BENCH         "Build benchmarks"                      ${FMTLOG_IS_TOP_LEVEL})
option(FMTLOG_USE_HEADER_ONLY_FMT "Use fmt in header-only mode"           ON)
option(FMTLOG_USE_EXTERNAL_FMT    "Use preinstalled fmt via find_package" OFF)

# Dependencies: {fmt} 12.2.1 and platform threads
if(NOT TARGET fmt::fmt-header-only AND NOT TARGET fmt::fmt)
  if(FMTLOG_USE_EXTERNAL_FMT OR NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/fmt/CMakeLists.txt")
    find_package(fmt 12.2.1 CONFIG REQUIRED)
  else()
    set(FMT_DOC     OFF CACHE BOOL "" FORCE)
    set(FMT_TEST    OFF CACHE BOOL "" FORCE)
    set(FMT_INSTALL OFF CACHE BOOL "" FORCE)
    add_subdirectory(fmt EXCLUDE_FROM_ALL)
  endif()
endif()
find_package(Threads REQUIRED)

# Header-only C++20 library target
add_library(fmtlog INTERFACE)
add_library(fmtlog::fmtlog ALIAS fmtlog)
target_compile_features(fmtlog INTERFACE cxx_std_20)
target_include_directories(fmtlog INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
if(MSVC)
  # Enable C++20 conforming __VA_OPT__ preprocessor and UTF-8 charset for {fmt}
  target_compile_options(fmtlog INTERFACE /Zc:preprocessor /utf-8)
endif()

if(FMTLOG_USE_HEADER_ONLY_FMT)
  target_link_libraries(fmtlog INTERFACE fmt::fmt-header-only Threads::Threads)
else()
  target_compile_definitions(fmtlog INTERFACE FMTLOG_USE_COMPILED_FMT=1)
  target_link_libraries(fmtlog INTERFACE fmt::fmt Threads::Threads)
endif()

if(FMTLOG_BUILD_TESTS)
  include(CTest)
  enable_testing()
  add_subdirectory(test)
endif()

if(FMTLOG_BUILD_EXAMPLES)
  add_subdirectory(example)
endif()

if(FMTLOG_BUILD_BENCH)
  add_subdirectory(bench)
endif()
