add_library(dream_aw STATIC
  aw_board.cpp
  aw_flash.cpp
  aw_machine.cpp
  aw_pad.cpp
  aw_rom_board.cpp
  g1_dma.cpp
)
target_include_directories(dream_aw PUBLIC ${DREAM_ROOT}/framework)
target_link_libraries(dream_aw PUBLIC dream::runtime)
dream_target_defaults(dream_aw)
add_library(dream::aw ALIAS dream_aw)

if(DREAM_BUILD_TESTS)
  add_executable(dream_aw_tests tests/test_cart.cpp ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp)
  target_include_directories(dream_aw_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
  target_link_libraries(dream_aw_tests PRIVATE dream::aw)
  dream_target_defaults(dream_aw_tests)
  add_test(NAME aw.unit COMMAND dream_aw_tests)
endif()
