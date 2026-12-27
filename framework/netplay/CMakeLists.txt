set(_gekko "${DREAM_ROOT}/third_party/GekkoNet/GekkoLib")
file(GLOB _sources CONFIGURE_DEPENDS "${_gekko}/src/*.cpp")
add_library(dream_gekko STATIC ${_sources})
target_include_directories(dream_gekko SYSTEM PUBLIC "${_gekko}/include"
  PRIVATE "${_gekko}/include/private" "${_gekko}/thirdparty")
target_compile_definitions(dream_gekko PUBLIC GEKKONET_STATIC GEKKONET_NO_ASIO PRIVATE NOMINMAX)
if(MSVC)
  target_compile_options(dream_gekko PRIVATE /Zc:__cplusplus /utf-8)
endif()

add_library(dream_netplay STATIC history.cpp machine.cpp driver.cpp compatibility.cpp)
target_link_libraries(dream_netplay PUBLIC dream::boot dream::translator dream_gekko)
if(TARGET dream_audio)
  target_link_libraries(dream_netplay PUBLIC dream::audio)
  target_compile_definitions(dream_netplay PUBLIC DREAM_WITH_AUDIO)
endif()
dream_target_defaults(dream_netplay)
add_library(dream::netplay ALIAS dream_netplay)

# Keep the local test transport and command-line checks out of the simulation library.
add_library(dream_netplay_headless STATIC verify.cpp loopback.cpp room.cpp transport/udp_worker.cpp
  diagnostics/match_trace.cpp)
target_link_libraries(dream_netplay_headless PUBLIC dream::netplay PRIVATE ws2_32 winmm)
if(DREAM_RENDERER)
  target_sources(dream_netplay_headless PRIVATE window.cpp playback.cpp lobby_window.cpp lobby_view.cpp)
  target_link_libraries(dream_netplay_headless PRIVATE dream_video_queue dream_imgui)
endif()
dream_target_defaults(dream_netplay_headless)

if(DREAM_BUILD_TESTS)
  add_executable(dream_netplay_tests tests/history.cpp tests/write_tracking.cpp tests/lobby.cpp
    tests/playback_gap.cpp
    "${DREAM_ROOT}/framework/runtime/tests/test_main.cpp")
  target_include_directories(dream_netplay_tests SYSTEM PRIVATE "${DREAM_ROOT}/third_party/doctest")
  target_link_libraries(dream_netplay_tests PRIVATE dream_netplay_headless)
  if(TARGET dream::render_window)
    target_sources(dream_netplay_tests PRIVATE tests/window_input.cpp tests/window_video.cpp)
    target_link_libraries(dream_netplay_tests PRIVATE dream_video_queue)
    if(WIN32 AND TARGET SDL3::SDL3-shared)
      add_custom_command(TARGET dream_netplay_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
                "$<TARGET_FILE_DIR:dream_netplay_tests>")
    endif()
  endif()
  dream_target_defaults(dream_netplay_tests)
  add_test(NAME netplay.history COMMAND dream_netplay_tests)
endif()
