set(_gekko "${DREAM_ROOT}/third_party/GekkoNet/GekkoLib")
file(GLOB _sources CONFIGURE_DEPENDS "${_gekko}/src/*.cpp")
add_library(dream_gekko STATIC ${_sources})
target_include_directories(dream_gekko SYSTEM PUBLIC "${_gekko}/include"
  PRIVATE "${_gekko}/include/private" "${_gekko}/thirdparty")
target_compile_definitions(dream_gekko PUBLIC GEKKONET_STATIC GEKKONET_NO_ASIO PRIVATE NOMINMAX)
if(MSVC)
  target_compile_options(dream_gekko PRIVATE /Zc:__cplusplus /utf-8)
endif()

# Simulation and checksums have no lobby, socket or launcher dependencies.
add_library(dream_netplay STATIC history.cpp fingerprint.cpp machine.cpp session_profile.cpp
  driver.cpp compatibility.cpp)
target_link_libraries(dream_netplay PUBLIC dream::session dream_gekko)
dream_target_defaults(dream_netplay)
add_library(dream::netplay ALIAS dream_netplay)

add_library(dream_netplay_transport STATIC room.cpp transport/udp_worker.cpp)
target_link_libraries(dream_netplay_transport PUBLIC dream::netplay PRIVATE ws2_32 winmm)
dream_target_defaults(dream_netplay_transport)

add_library(dream_netplay_headless STATIC verify.cpp loopback.cpp diagnostics/match_trace.cpp)
target_link_libraries(dream_netplay_headless PUBLIC dream_netplay_transport PRIVATE winmm)
dream_target_defaults(dream_netplay_headless)

add_library(dream_netplay_entry STATIC window_entry.cpp)
target_link_libraries(dream_netplay_entry PUBLIC dream_netplay_headless)
if(TARGET dream::render_window)
  add_library(dream_netplay_window STATIC window.cpp playback.cpp lobby_window.cpp lobby_view.cpp)
  target_link_libraries(dream_netplay_window PUBLIC dream_netplay_transport
    PRIVATE dream::boot dream::video dream_imgui winmm)
  dream_target_defaults(dream_netplay_window)
  target_link_libraries(dream_netplay_entry PRIVATE dream_netplay_window)
endif()
dream_target_defaults(dream_netplay_entry)

if(DREAM_BUILD_TESTS)
  add_executable(dream_netplay_tests tests/test_entry.cpp tests/history.cpp tests/write_tracking.cpp tests/lobby.cpp
    tests/playback_gap.cpp tests/window_video.cpp
    "${DREAM_ROOT}/framework/runtime/tests/test_main.cpp")
  target_include_directories(dream_netplay_tests SYSTEM PRIVATE "${DREAM_ROOT}/third_party/doctest")
  target_link_libraries(dream_netplay_tests PRIVATE dream_netplay_entry dream::video)
  if(TARGET dream::render_window)
    target_sources(dream_netplay_tests PRIVATE tests/window_input.cpp)
    target_link_libraries(dream_netplay_tests PRIVATE dream::render_window)
    if(WIN32 AND TARGET SDL3::SDL3-shared)
      add_custom_command(TARGET dream_netplay_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
                "$<TARGET_FILE_DIR:dream_netplay_tests>")
    endif()
  endif()
  dream_target_defaults(dream_netplay_tests)
  add_test(NAME netplay.history COMMAND dream_netplay_tests)
endif()
