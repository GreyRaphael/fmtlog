cmake_minimum_required(VERSION 3.16)

project(fmtlog VERSION 2.0.0 LANGUAGES CXX)

string(COMPARE EQUAL "${CMAKE_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}" FMTLOG_IS_TOP_LEVEL)

option(FMTLOG_BUILD_TESTS "Build fmtlog unit tests" ${FMTLOG_IS_TOP_LEVEL})
option(FMTLOG_BUILD_BENCH "Build fmtlog benchmarks" ${FMTLOG_IS_TOP_LEVEL})
option(FMTLOG_INSTALL "Install fmtlog headers and CMake package" ${FMTLOG_IS_TOP_LEVEL})
option(FMTLOG_USE_HEADER_ONLY_FMT "Use fmtlib in header-only mode by default" ON)
option(FMTLOG_USE_EXTERNAL_FMT "Find preinstalled fmt via find_package instead of bundled submodule" OFF)

if(NOT TARGET fmt::fmt-header-only AND NOT TARGET fmt::fmt)
  if(FMTLOG_USE_EXTERNAL_FMT OR NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/fmt/CMakeLists.txt")
    find_package(fmt 12.2.1 CONFIG REQUIRED)
  else()
    set(FMT_DOC OFF CACHE BOOL "Disable fmt docs" FORCE)
    set(FMT_TEST OFF CACHE BOOL "Disable fmt tests" FORCE)
    set(FMT_INSTALL ${FMTLOG_INSTALL} CACHE BOOL "Install fmt alongside fmtlog" FORCE)
    add_subdirectory(fmt)
  endif()
endif()

find_package(Threads REQUIRED)

add_library(fmtlog INTERFACE)
add_library(fmtlog::fmtlog ALIAS fmtlog)

target_compile_features(fmtlog INTERFACE cxx_std_20)
target_include_directories(fmtlog INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

if(FMTLOG_USE_HEADER_ONLY_FMT)
  target_link_libraries(fmtlog INTERFACE fmt::fmt-header-only Threads::Threads)
else()
  target_compile_definitions(fmtlog INTERFACE FMTLOG_USE_COMPILED_FMT=1)
  target_link_libraries(fmtlog INTERFACE fmt::fmt Threads::Threads)
endif()

if(FMTLOG_INSTALL)
  include(GNUInstallDirs)
  include(CMakePackageConfigHelpers)

  install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/fmtlog"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
  )

  install(TARGETS fmtlog EXPORT fmtlogTargets)

  configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/fmtlogConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/fmtlogConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/fmtlog"
  )

  write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/fmtlogConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
  )

  install(EXPORT fmtlogTargets
    FILE fmtlogTargets.cmake
    NAMESPACE fmtlog::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/fmtlog"
  )

  install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/fmtlogConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/fmtlogConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/fmtlog"
  )
endif()

if(FMTLOG_BUILD_TESTS)
  include(CTest)
  enable_testing()
  add_subdirectory(test)
endif()

if(FMTLOG_BUILD_BENCH AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/bench/CMakeLists.txt")
  add_subdirectory(bench)
endif()
