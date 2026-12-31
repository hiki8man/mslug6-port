add_library(dream_native STATIC EXCLUDE_FROM_ALL helpers.cpp sdk.cpp ninja.cpp texture_state.cpp audio.cpp)
target_sources(dream_native PRIVATE kamui.cpp)
target_sources(dream_native PRIVATE movstr.cpp)
target_sources(dream_native PRIVATE adx.cpp)
target_sources(dream_native PRIVATE graphics.cpp)
target_sources(dream_native PRIVATE system/return_path.cpp system/scan.cpp system/idle.cpp)
target_sources(dream_native PRIVATE system/fiber.cpp system/manager.cpp)
target_sources(dream_native PRIVATE system/bulk.cpp)
target_sources(dream_native PRIVATE ninja/vertex.cpp ninja/state.cpp ninja/draw2d.cpp ninja/draw.cpp)
target_sources(dream_native PRIVATE ninja/projection.cpp ninja/draw3d.cpp)
target_sources(dream_native PRIVATE ninja/clip.cpp ninja/clip_geometry.cpp)
target_sources(dream_native PRIVATE ninja/context.cpp ninja/matrix.cpp ninja/palette.cpp ninja/texture.cpp)
add_library(dream::native ALIAS dream_native)
target_include_directories(dream_native PUBLIC "${DREAM_ROOT}/framework")
target_link_libraries(dream_native PUBLIC dream::runtime)
dream_target_defaults(dream_native)

if(DREAM_BUILD_TESTS)
  add_executable(dream_native_tests tests/test_native.cpp tests/test_sdk.cpp tests/test_ninja.cpp
    tests/test_kamui.cpp
    tests/test_movstr.cpp
    tests/test_adx.cpp
    tests/test_system_return.cpp tests/test_system_scan.cpp tests/test_system_idle.cpp
    tests/test_system_fiber.cpp tests/test_system_manager.cpp
    tests/test_bulk.cpp
    tests/test_graphics.cpp
    tests/test_draw_trace.cpp
    tests/test_projection.cpp tests/test_draw3d.cpp
    tests/test_clip.cpp tests/test_clip_geometry.cpp
    tests/test_ninja_draw.cpp
    tests/test_ninja_resources.cpp
    tests/test_texture_state.cpp tests/test_audio.cpp
    "${DREAM_ROOT}/framework/runtime/tests/test_main.cpp")
  target_include_directories(dream_native_tests SYSTEM PRIVATE "${DREAM_ROOT}/third_party/doctest")
  target_link_libraries(dream_native_tests PRIVATE dream::native)
  dream_target_defaults(dream_native_tests)
  add_test(NAME native.unit COMMAND dream_native_tests)

  # The SDK reads the process environment once, before either launcher starts.
  add_executable(dream_sdk_policy_tests tests/test_sdk_policy.cpp)
  target_link_libraries(dream_sdk_policy_tests PRIVATE dream::native)
  dream_target_defaults(dream_sdk_policy_tests)
  add_test(NAME native.policy COMMAND dream_sdk_policy_tests)
  set_tests_properties(native.policy PROPERTIES
    ENVIRONMENT "DREAM_SDK_STATS=1;DREAM_ARM7_MANATEE=1;DREAM_SDK_MODULES=-manatee,-system,-shc,+shc,-manager")
endif()
