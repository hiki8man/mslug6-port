add_subdirectory("${DREAM_ROOT}/third_party/lzma-sdk-26.06" lzma-sdk EXCLUDE_FROM_ALL)
add_library(dream_rom STATIC rom_setup.cpp cartridge_loader.cpp seven_zip.cpp)
target_link_libraries(dream_rom PUBLIC dream::aw PRIVATE miniz aw_seven_zip)
target_include_directories(dream_rom SYSTEM PRIVATE "${DREAM_ROOT}/third_party/libchdr/deps/miniz-3.1.2")
if(TARGET dream::render_window)
  target_link_libraries(dream_rom PRIVATE SDL3::SDL3)
  target_compile_definitions(dream_rom PRIVATE DREAM_WITH_RENDERER)
endif()
dream_target_defaults(dream_rom)
add_library(dream::rom ALIAS dream_rom)

if(DREAM_BUILD_TESTS)
  add_executable(dream_rom_loader_tests tests/test_cartridge_loader.cpp tests/test_seven_zip.cpp
    "${DREAM_ROOT}/framework/runtime/tests/test_main.cpp")
  target_include_directories(dream_rom_loader_tests SYSTEM PRIVATE
    "${DREAM_ROOT}/third_party/libchdr/deps/miniz-3.1.2" "${DREAM_ROOT}/third_party/doctest")
  target_link_libraries(dream_rom_loader_tests PRIVATE dream::rom miniz)
  if(WIN32 AND TARGET SDL3::SDL3-shared)
    add_custom_command(TARGET dream_rom_loader_tests POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
              "$<TARGET_FILE_DIR:dream_rom_loader_tests>")
  endif()
  dream_target_defaults(dream_rom_loader_tests)
  add_test(NAME rom.loader COMMAND dream_rom_loader_tests)
endif()
