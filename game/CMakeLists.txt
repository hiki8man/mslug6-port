include("${DREAM_ROOT}/cmake/AwGame.cmake")

add_library(mslug6_native STATIC
  native/bindings.cpp
  native/sys/table_ops.cpp
  native/game/render_ops.cpp
)
target_include_directories(mslug6_native PUBLIC "${DREAM_ROOT}")
target_link_libraries(mslug6_native PUBLIC dream::native)
dream_target_defaults(mslug6_native)

set(_cheats
  patches/cheats/time.cpp
  patches/cheats/invincible.cpp
  patches/cheats/rush.cpp
  patches/cheats/ammo.cpp
  patches/cheats/grenades.cpp
)
set(_sources
  ${_cheats}
  i18n/translations.cpp
  settings/arcade_settings.cpp
  patches/debug_menu.cpp
  patches/loading_optimization.cpp
  patches/render_timing.cpp
  patches/maximum_brightness.cpp
  patches/remove_overscan_bars.cpp
  patches/stage_2_boss_sky.cpp
  patches/map_preload.cpp
)
if(TARGET dream::render_window)
  list(APPEND _sources render/sprite_draws.cpp)
endif()

set(_hook hooks/apply.py)
if(DREAM_NETPLAY)
  list(APPEND _sources netplay/load.cpp)
  set(_hook hooks/netplay.py)
endif()

aw_add_game(
  PARTS 16
  SOURCES ${_sources}
  LIBRARIES mslug6_native
  HLE_DEFS native/overrides.def
  HLE_NAMESPACE dream::mslug6::native
  HOOK ${_hook}
  HOOK_DEPS hooks/apply.py hooks/arcade_settings.py hooks/cheats.py hooks/hud.py hooks/map_preload.py
            hooks/maximum_brightness.py hooks/render_timing.py hooks/sprite_draws.py hooks/warning_idle.py
)

if(DREAM_BUILD_TESTS)
  add_executable(mslug6_native_tests tests/test_native.cpp tests/test_cheats.cpp
    tests/test_render_timing.cpp patches/render_timing.cpp
    tests/test_stage_2_boss_sky.cpp patches/stage_2_boss_sky.cpp
    tests/test_map_preload.cpp patches/map_preload.cpp ${_cheats}
    "${DREAM_ROOT}/framework/runtime/tests/test_main.cpp")
  target_include_directories(mslug6_native_tests SYSTEM PRIVATE "${DREAM_ROOT}/third_party/doctest")
  target_compile_definitions(mslug6_native_tests PRIVATE DREAM_WITH_RENDERER=1)
  target_link_libraries(mslug6_native_tests PRIVATE mslug6_native dream::patches dream::render)
  dream_target_defaults(mslug6_native_tests)
  add_test(NAME game.native COMMAND mslug6_native_tests)
endif()
