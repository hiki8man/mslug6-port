function(dream_input_test name library)
  add_executable(dream_${name}_tests test_${name}.cpp)
  target_link_libraries(dream_${name}_tests PRIVATE ${library})
  target_include_directories(dream_${name}_tests PRIVATE ${DREAM_ROOT}/framework/render/include)
  dream_target_defaults(dream_${name}_tests)
  add_test(NAME input.${name} COMMAND dream_${name}_tests)
endfunction()

dream_input_test(devices dream::input)
if(TARGET dream::render_window)
  dream_input_test(window_input dream::render_window)
  target_sources(dream_window_input_tests PRIVATE test_menu_navigation.cpp)
  target_link_libraries(dream_window_input_tests PRIVATE dream_imgui)
  target_sources(dream_window_input_tests PRIVATE ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
  target_include_directories(dream_window_input_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
endif()

if(WIN32 AND TARGET SDL3::SDL3-shared)
  # Both executables run from this same directory, even if built individually.
  add_custom_target(dream_input_test_sdl
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:dream_devices_tests>"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
            "$<TARGET_FILE_DIR:dream_devices_tests>")
  add_dependencies(dream_devices_tests dream_input_test_sdl)
  if(TARGET dream_window_input_tests)
    add_dependencies(dream_window_input_tests dream_input_test_sdl)
  endif()
endif()
