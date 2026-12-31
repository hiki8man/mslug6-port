find_package(Threads REQUIRED)
add_library(dream_slot_store STATIC slot_store.cpp)
target_include_directories(dream_slot_store PUBLIC
  "${DREAM_ROOT}/framework" "${DREAM_ROOT}/framework/runtime/include")
target_include_directories(dream_slot_store SYSTEM PRIVATE
  "${DREAM_ROOT}/third_party/libchdr/deps/miniz-3.1.2")
target_link_libraries(dream_slot_store PRIVATE miniz Threads::Threads)
dream_target_defaults(dream_slot_store)
add_library(dream::state ALIAS dream_slot_store)

if(DREAM_BUILD_TESTS)
  add_executable(dream_state_tests tests/test_slot_store.cpp tests/test_paged_image.cpp
    "${DREAM_ROOT}/framework/runtime/tests/test_main.cpp")
  target_include_directories(dream_state_tests SYSTEM PRIVATE "${DREAM_ROOT}/third_party/doctest")
  target_link_libraries(dream_state_tests PRIVATE dream::state)
  dream_target_defaults(dream_state_tests)
  add_test(NAME state.unit COMMAND dream_state_tests)
endif()
