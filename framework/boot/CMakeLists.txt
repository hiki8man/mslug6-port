add_library(dream_boot STATIC
  boot_main.cpp
  boot_cli.cpp
  boot_debug.cpp
  execution_log.cpp
  boot_diagnostics.cpp
)
target_link_libraries(dream_boot PUBLIC dream::session)
find_package(Threads REQUIRED)
target_link_libraries(dream_boot PRIVATE dream::state)
target_link_libraries(dream_boot PRIVATE dream::sequence)

if(TARGET dream::render_window)
  target_sources(dream_boot PRIVATE boot_video.cpp boot_window.cpp
    window_run.cpp video/guest_video.cpp video/capture.cpp video/input.cpp video/stress.cpp)
  target_link_libraries(dream_boot PUBLIC dream::render_window PRIVATE dream::video)
  target_compile_definitions(dream_boot PUBLIC DREAM_WITH_RENDERER)
endif()
dream_target_defaults(dream_boot)
add_library(dream::boot ALIAS dream_boot)

if(DREAM_BUILD_TESTS)
  add_executable(dream_video_queue_tests tests/test_video_queue.cpp
    tests/test_render_sequence.cpp tests/test_ninja_commands.cpp tests/test_ninja_matcher.cpp
    tests/test_ninja_live.cpp
    ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
  target_include_directories(dream_video_queue_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
  target_link_libraries(dream_video_queue_tests PRIVATE dream::video dream::sequence)
  dream_target_defaults(dream_video_queue_tests)
  add_test(NAME boot.video_queue COMMAND dream_video_queue_tests)

  add_executable(dream_miss_log_tests tests/test_miss_log.cpp
    ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
  target_include_directories(dream_miss_log_tests PRIVATE ${DREAM_ROOT}/framework)
  target_include_directories(dream_miss_log_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
  target_link_libraries(dream_miss_log_tests PRIVATE dream::session Threads::Threads)
  dream_target_defaults(dream_miss_log_tests)
  add_test(NAME boot.miss_log COMMAND dream_miss_log_tests)

  if(DREAM_RUNTIME_INTERPRETER)
    add_executable(dream_fallback_tests tests/test_fallback_report.cpp
      boot_diagnostics.cpp
      ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
    target_include_directories(dream_fallback_tests PRIVATE ${DREAM_ROOT}/framework)
    target_include_directories(dream_fallback_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
    target_link_libraries(dream_fallback_tests PRIVATE dream::session)
    dream_target_defaults(dream_fallback_tests)
    add_test(NAME boot.fallback COMMAND dream_fallback_tests)
  endif()

  if(DREAM_DEV_INTERPRETER)
    add_executable(dream_discovery_tests tests/test_discovery_log.cpp
      ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
    target_include_directories(dream_discovery_tests PRIVATE ${DREAM_ROOT}/framework)
    target_include_directories(dream_discovery_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
    target_link_libraries(dream_discovery_tests PRIVATE dream::runtime dream::translator)
    dream_target_defaults(dream_discovery_tests)
    add_test(NAME boot.discovery COMMAND dream_discovery_tests)
  endif()
endif()
