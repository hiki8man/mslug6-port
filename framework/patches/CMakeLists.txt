add_library(dream_patches STATIC patches.cpp)
target_include_directories(dream_patches PUBLIC "${DREAM_ROOT}/framework")
target_link_libraries(dream_patches PUBLIC dream::runtime PRIVATE dream::render)
dream_target_defaults(dream_patches)
add_library(dream::patches ALIAS dream_patches)

if(DREAM_BUILD_TESTS)
  add_executable(dream_patch_tests test_patches.cpp
    ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
  target_include_directories(dream_patch_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
  target_link_libraries(dream_patch_tests PRIVATE dream::patches dream::render)
  dream_target_defaults(dream_patch_tests)
  add_test(NAME patches.unit COMMAND dream_patch_tests)
endif()
