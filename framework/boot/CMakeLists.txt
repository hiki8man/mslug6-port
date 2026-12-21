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
)
target_link_libraries(dream_boot PUBLIC dream::aw dream::patches PRIVATE dream::translator dream::rom)
find_package(Threads REQUIRED)
add_library(dream_slot_store STATIC slot_store.cpp)
target_include_directories(dream_slot_store PUBLIC ${DREAM_ROOT}/framework)
target_include_directories(dream_slot_store SYSTEM PRIVATE
  "${DREAM_ROOT}/third_party/libchdr/deps/miniz-3.1.2")
target_link_libraries(dream_slot_store PRIVATE miniz Threads::Threads)
dream_target_defaults(dream_slot_store)
target_link_libraries(dream_boot PRIVATE dream_slot_store)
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
    ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
  target_include_directories(dream_video_queue_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
  target_link_libraries(dream_video_queue_tests PRIVATE dream_video_queue dream_slot_store)
  dream_target_defaults(dream_video_queue_tests)
  add_test(NAME boot.video_queue COMMAND dream_video_queue_tests)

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
