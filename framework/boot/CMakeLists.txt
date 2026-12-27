add_library(dream_boot STATIC
  boot_main.cpp
  guest_run.cpp
  memory_slot.cpp
  boot_cli.cpp
  boot_debug.cpp
  execution_log.cpp
  boot_diagnostics.cpp
  boot_machine.cpp
  boot_socd.cpp
  boot_profile.cpp
  miss_log.cpp
)
target_link_libraries(dream_boot PUBLIC dream::aw dream::patches PRIVATE dream::translator dream::rom)
if(DREAM_RUNTIME_INTERPRETER)
  target_sources(dream_boot PRIVATE fallback_report.cpp)
endif()
find_package(Threads REQUIRED)
add_library(dream_slot_store STATIC slot_store.cpp)
target_include_directories(dream_slot_store PUBLIC ${DREAM_ROOT}/framework)
target_include_directories(dream_slot_store SYSTEM PRIVATE
  "${DREAM_ROOT}/third_party/libchdr/deps/miniz-3.1.2")
target_link_libraries(dream_slot_store PRIVATE miniz Threads::Threads)
dream_target_defaults(dream_slot_store)
target_link_libraries(dream_boot PRIVATE dream_slot_store)
add_library(dream_sequence STATIC video/render_sequence.cpp)
target_include_directories(dream_sequence PUBLIC ${DREAM_ROOT}/framework)
target_link_libraries(dream_sequence PUBLIC dream::render)
dream_target_defaults(dream_sequence)
target_link_libraries(dream_boot PRIVATE dream_sequence)
add_executable(dream_render_sequence video/sequence_main.cpp)
target_link_libraries(dream_render_sequence PRIVATE dream_sequence)
dream_target_defaults(dream_render_sequence)
if(TARGET dream::render_window)
  target_link_libraries(dream_render_sequence PRIVATE dream::render_window)
  target_compile_definitions(dream_render_sequence PRIVATE DREAM_WITH_RENDERER)
  if(WIN32 AND TARGET SDL3::SDL3-shared)
    add_custom_command(TARGET dream_render_sequence POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
              "$<TARGET_FILE_DIR:dream_render_sequence>")
  endif()
endif()
if(TARGET dream::render_window OR DREAM_BUILD_TESTS)
  # The producer, snapshots and input latches also run without a window in unit tests.
  add_library(dream_video_queue STATIC video/video_queue.cpp)
  target_include_directories(dream_video_queue PUBLIC ${DREAM_ROOT}/framework ${DREAM_ROOT}/framework/render/include)
  target_link_libraries(dream_video_queue PUBLIC dream::runtime Threads::Threads)
  dream_target_defaults(dream_video_queue)
endif()

if(TARGET dream::render_window)
  target_sources(dream_boot PRIVATE boot_video.cpp boot_window.cpp
    window_run.cpp video/guest_video.cpp video/capture.cpp video/input.cpp video/stress.cpp)
  target_link_libraries(dream_boot PUBLIC dream::render_window PRIVATE dream_video_queue)
  target_compile_definitions(dream_boot PUBLIC DREAM_WITH_RENDERER)
endif()
if(TARGET dream_audio)
  target_link_libraries(dream_boot PRIVATE dream::audio)
  target_compile_definitions(dream_boot PRIVATE DREAM_WITH_AUDIO)
endif()
dream_target_defaults(dream_boot)
add_library(dream::boot ALIAS dream_boot)

if(DREAM_BUILD_TESTS)
  add_executable(dream_video_queue_tests tests/test_video_queue.cpp tests/test_slot_store.cpp
    tests/test_render_sequence.cpp
    ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
  target_include_directories(dream_video_queue_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
  target_link_libraries(dream_video_queue_tests PRIVATE dream_video_queue dream_slot_store dream_sequence)
  dream_target_defaults(dream_video_queue_tests)
  add_test(NAME boot.video_queue COMMAND dream_video_queue_tests)

  add_executable(dream_miss_log_tests tests/test_miss_log.cpp miss_log.cpp
    ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
  target_include_directories(dream_miss_log_tests PRIVATE ${DREAM_ROOT}/framework)
  target_include_directories(dream_miss_log_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
  target_link_libraries(dream_miss_log_tests PRIVATE dream::runtime dream::translator Threads::Threads)
  dream_target_defaults(dream_miss_log_tests)
  add_test(NAME boot.miss_log COMMAND dream_miss_log_tests)

  if(DREAM_RUNTIME_INTERPRETER)
    add_executable(dream_fallback_tests tests/test_fallback_report.cpp fallback_report.cpp
      boot_diagnostics.cpp
      ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
    target_include_directories(dream_fallback_tests PRIVATE ${DREAM_ROOT}/framework)
    target_include_directories(dream_fallback_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
    target_link_libraries(dream_fallback_tests PRIVATE dream::runtime dream::translator)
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
