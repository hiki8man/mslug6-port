# Match and offline execution share the profile ABI even without a window host.
add_library(dream_session STATIC execution.cpp boot_profile.cpp machine_adapter.cpp miss_log.cpp)
target_link_libraries(dream_session PUBLIC dream::machine dream::translator PRIVATE dream::rom)
if(DREAM_RUNTIME_INTERPRETER)
  target_sources(dream_session PRIVATE fallback_report.cpp)
endif()
if(TARGET dream::render_window)
  # GameProfile and BootOptions carry presentation settings. Only their headers
  # are needed here, not the renderer implementation or the launcher.
  target_include_directories(dream_session PUBLIC "${DREAM_ROOT}/framework/render/include")
  # backend.h defines a single inline backend table across all consumers.
  # Forward its build flags without pulling graphics libraries into the core.
  target_compile_definitions(dream_session PUBLIC DREAM_WITH_RENDERER
    "$<TARGET_PROPERTY:dream::render_window,INTERFACE_COMPILE_DEFINITIONS>")
endif()
dream_target_defaults(dream_session)
add_library(dream::session ALIAS dream_session)

if(DREAM_BUILD_TESTS)
  add_executable(dream_session_tests tests/test_execution.cpp
    "${DREAM_ROOT}/framework/runtime/tests/test_main.cpp")
  target_include_directories(dream_session_tests SYSTEM PRIVATE "${DREAM_ROOT}/third_party/doctest")
  target_link_libraries(dream_session_tests PRIVATE dream::session)
  dream_target_defaults(dream_session_tests)
  if(WIN32 AND TARGET SDL3::SDL3-shared)
    add_custom_command(TARGET dream_session_tests POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
              "$<TARGET_FILE_DIR:dream_session_tests>")
  endif()
  add_test(NAME session.execution COMMAND dream_session_tests)
endif()
