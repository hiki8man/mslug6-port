# Runtime board, guest dispatch and checkpoints. The launcher supplies a
# resolved machine configuration rather than leaking its CLI or game profile.
add_library(dream_machine STATIC
  machine.cpp
  guest_run.cpp
  memory_slot.cpp
  socd.cpp
)
target_link_libraries(dream_machine PUBLIC dream::aw dream::patches)
if(TARGET dream_audio)
  # BootMachine embeds its sink, so every consumer must see the same layout.
  target_link_libraries(dream_machine PUBLIC dream::audio)
  target_compile_definitions(dream_machine PUBLIC DREAM_WITH_AUDIO)
endif()
dream_target_defaults(dream_machine)
add_library(dream::machine ALIAS dream_machine)

if(DREAM_BUILD_TESTS)
  add_executable(dream_machine_tests tests/test_machine.cpp
    ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
  target_include_directories(dream_machine_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
  target_link_libraries(dream_machine_tests PRIVATE dream::machine)
  if(WIN32 AND TARGET SDL3::SDL3-shared)
    add_custom_command(TARGET dream_machine_tests POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
              "$<TARGET_FILE_DIR:dream_machine_tests>")
  endif()
  dream_target_defaults(dream_machine_tests)
  add_test(NAME machine.unit COMMAND dream_machine_tests)
endif()
