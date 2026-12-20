add_library(dream_native STATIC EXCLUDE_FROM_ALL helpers.cpp)
add_library(dream::native ALIAS dream_native)
target_include_directories(dream_native PUBLIC "${DREAM_ROOT}/framework")
target_link_libraries(dream_native PUBLIC dream::runtime)
dream_target_defaults(dream_native)

if(DREAM_BUILD_TESTS)
  add_executable(dream_native_tests tests/test_native.cpp
    "${DREAM_ROOT}/framework/runtime/tests/test_main.cpp")
  target_include_directories(dream_native_tests SYSTEM PRIVATE "${DREAM_ROOT}/third_party/doctest")
  target_link_libraries(dream_native_tests PRIVATE dream::native)
  dream_target_defaults(dream_native_tests)
  add_test(NAME native.unit COMMAND dream_native_tests)
endif()
