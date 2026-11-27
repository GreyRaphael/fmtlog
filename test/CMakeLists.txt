function(fmtlog_configure_test_target target)
  target_link_libraries(${target} PRIVATE fmtlog::fmtlog)
  target_compile_features(${target} PRIVATE cxx_std_20)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /WX)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
endfunction()

add_executable(smoke_test smoke_test.cc)
fmtlog_configure_test_target(smoke_test)
add_test(NAME smoke_test COMMAND smoke_test)

add_executable(clock_queue_test clock_queue_test.cc)
fmtlog_configure_test_target(clock_queue_test)
add_test(NAME clock_queue_test COMMAND clock_queue_test)

add_executable(codec_pattern_test codec_pattern_test.cc)
fmtlog_configure_test_target(codec_pattern_test)
add_test(NAME codec_pattern_test COMMAND codec_pattern_test)

add_executable(api_test api_test.cc)
fmtlog_configure_test_target(api_test)
add_test(NAME api_test COMMAND api_test)

add_executable(multithread_test multithread_test.cc)
fmtlog_configure_test_target(multithread_test)
add_test(NAME multithread_test COMMAND multithread_test)

add_executable(edge_cases_test edge_cases_test.cc odr_helper.cc)
fmtlog_configure_test_target(edge_cases_test)
add_test(NAME edge_cases_test COMMAND edge_cases_test)

add_executable(block_oversize_test block_oversize_test.cc)
fmtlog_configure_test_target(block_oversize_test)
add_test(NAME block_oversize_test COMMAND block_oversize_test)

add_executable(no_short_macros_test no_short_macros_test.cc)
fmtlog_configure_test_target(no_short_macros_test)
add_test(NAME no_short_macros_test COMMAND no_short_macros_test)
