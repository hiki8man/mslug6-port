add_executable(dream_runtime_tests
  test_main.cpp
  test_fenv.cpp
  test_fp_math.cpp
  test_memory.cpp
  test_system.cpp
  test_devinterp.cpp
  test_discovery.cpp
  test_bios.cpp
  test_maple.cpp
  test_memcard.cpp
  test_pvr.cpp
  test_host_draw.cpp
  test_vertex_layout.cpp
  test_arm7.cpp
  test_arm7_manatee.cpp
  test_mixer.cpp
  test_g2dma.cpp
  test_sysblock.cpp
  test_rtc.cpp
  test_overlay.cpp
  test_i18n.cpp
  test_socd.cpp
  ../../machine/socd.cpp
)
target_include_directories(dream_runtime_tests PRIVATE ${DREAM_ROOT}/framework)
target_include_directories(dream_runtime_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
target_link_libraries(dream_runtime_tests PRIVATE dream::runtime)
dream_target_defaults(dream_runtime_tests)
add_test(NAME runtime.unit COMMAND dream_runtime_tests)
