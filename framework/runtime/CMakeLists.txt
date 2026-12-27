# dream_runtime: the host-side Dreamcast. Memory, scheduler, HLE and hardware cores land here in
# Phase 2 (WP2.1 to WP2.7): the floating-point environment layer from ADR 16, the SH-4 ABI and FPU
# helpers emitted code calls, and the address space (mem/).
if(DREAM_NETPLAY AND DREAM_RENDERER)
  set_property(SOURCE src/aica/aica.cpp APPEND PROPERTY COMPILE_DEFINITIONS DREAM_AICA_LISTENER)
endif()
add_library(dream_runtime STATIC
  src/fenv.cpp
  src/sh4/abi_bare.cpp
  src/sh4/fsca.cpp
  src/mem/dc_memory.cpp
  src/sched/scheduler.cpp
  src/sh4/intc.cpp
  src/sh4/tmu.cpp
  src/holly/intc.cpp
  src/holly/sysblock.cpp
  src/holly/g2dma.cpp
  src/sh4/dmac.cpp
  src/pvr/spg.cpp
  src/pvr/core.cpp
  src/system.cpp
  src/gdrom/disc.cpp
  src/hle/flash.cpp
  src/hle/bios.cpp
  src/maple/maple.cpp
  src/aica/arm7.cpp
  src/aica/aica.cpp
  src/aica/mixer.cpp
  src/i18n.cpp
  src/patch_menu.cpp
)
target_include_directories(dream_runtime PUBLIC include)
# libchdr (BSD-3, third_party) for CHD disc images; the static target avoids a runtime DLL search.
target_include_directories(dream_runtime SYSTEM PUBLIC ${DREAM_ROOT}/third_party/libchdr/include)
target_link_libraries(dream_runtime PUBLIC chdr-static dream::log PRIVATE dream::toml)
dream_target_defaults(dream_runtime)
if(DREAM_NETPLAY)
  target_compile_definitions(dream_runtime PUBLIC DREAM_NETPLAY=1)
endif()
add_library(dream::runtime ALIAS dream_runtime)

# Runtime fallback uses the same decoder as the translator. Replay and tracing are opt-in.
if(DREAM_RUNTIME_INTERPRETER)
  target_compile_definitions(dream_runtime PUBLIC DREAM_RUNTIME_INTERPRETER=1)
  target_sources(dream_runtime PRIVATE src/devinterp/interpreter.cpp)
  target_link_libraries(dream_runtime PRIVATE dream::sh4dec)
endif()
if(DREAM_DEV_INTERPRETER)
  target_compile_definitions(dream_runtime PUBLIC DREAM_DEV_INTERPRETER=1)
  target_sources(dream_runtime PRIVATE src/devinterp/replay.cpp)
endif()

if(DREAM_BUILD_TESTS)
  add_subdirectory(tests)
endif()
