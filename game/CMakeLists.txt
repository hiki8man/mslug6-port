# Metal Slug 6 (Atomiswave, ax3001). Translation happens at build time; because the generated unit
# for a 3.4 MB program is around 200 MB of C++, it is split into compile-sized parts so the build is
# parallel and an edit-build-run loop exists at all. Everything else matches dream_add_game().
#
# The Atomiswave board itself (ROM board, G1 DMA, BIOS flash, coin window) lives in aw/ at the top
# of this repository and is linked into the same executable.

set(_mslug6_dir ${CMAKE_CURRENT_SOURCE_DIR})
set(_mslug6_toml ${_mslug6_dir}/mslug6.toml)
set(_mslug6_bin ${_mslug6_dir}/extracted/mslug6_payload.bin)
set(_mslug6_symbols ${_mslug6_dir}/symbols.tsv)
set(_mslug6_hle_defs ${_mslug6_dir}/native/overrides.def)

add_library(mslug6_native STATIC
  ${_mslug6_dir}/native/crt/shc_crt.cpp
  ${_mslug6_dir}/native/aw/aw_sdk.cpp
  ${_mslug6_dir}/native/sys/table_ops.cpp
  ${_mslug6_dir}/native/game/render_ops.cpp
)
target_include_directories(mslug6_native PUBLIC ${DREAM_ROOT})
target_link_libraries(mslug6_native PUBLIC dream::runtime)
dream_target_defaults(mslug6_native)

if(DREAM_BUILD_TESTS)
  add_executable(mslug6_native_tests tests/test_native.cpp
    "${DREAM_ROOT}/framework/runtime/tests/test_main.cpp")
  target_include_directories(mslug6_native_tests SYSTEM PRIVATE "${DREAM_ROOT}/third_party/doctest")
  target_link_libraries(mslug6_native_tests PRIVATE mslug6_native)
  dream_target_defaults(mslug6_native_tests)
  add_test(NAME game.native COMMAND mslug6_native_tests)
endif()

if(NOT EXISTS ${_mslug6_bin})
  return()  # nobody's dump here: nothing to translate
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(_gen ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${_gen})

set(_parts 16)
set(_part_units "")
foreach(_i RANGE 0 15)
  if(_i LESS 10)
    set(_nn "0${_i}")
  else()
    set(_nn "${_i}")
  endif()
  list(APPEND _part_units ${_gen}/mslug6_part_${_nn}.cpp)
endforeach()

# One unit per [[relocations]] destination, named the way the generator names them.
set(_reloc_units "")
set(_reloc_headers "")
file(READ ${_mslug6_toml} _toml_text)
string(REGEX MATCHALL "dest = 0x[0-9A-Fa-f]+" _dests "${_toml_text}")
set(_seen "")
foreach(d IN LISTS _dests)
  string(REGEX REPLACE "dest = 0x" "" d "${d}")
  string(TOLOWER "${d}" d)
  list(APPEND _seen ${d})
  set(_nth 0)
  foreach(s IN LISTS _seen)
    if(s STREQUAL d)
      math(EXPR _nth "${_nth} + 1")
    endif()
  endforeach()
  if(_nth GREATER 1)
    set(d "${d}_${_nth}")
  endif()
  list(APPEND _reloc_units ${_gen}/mslug6_reloc_${d}.cpp)
  list(APPEND _reloc_headers ${_gen}/mslug6_reloc_${d}.h)
endforeach()

set(_splitter ${DREAM_ROOT}/tools/split_generated_unit.py)

add_custom_command(
  OUTPUT ${_part_units} ${_gen}/mslug6.h ${_reloc_units} ${_reloc_headers}
  COMMAND dream-translate game --config ${_mslug6_toml} --out-dir ${_gen}
          --hle-defs ${_mslug6_hle_defs} --hle-namespace dream::mslug6::native
  COMMAND ${Python3_EXECUTABLE} ${_splitter} ${_gen}/mslug6.cpp ${_gen}/mslug6_part ${_parts}
  COMMAND ${CMAKE_COMMAND} -E rm -f ${_gen}/mslug6.cpp
  DEPENDS dream-translate ${_mslug6_toml} ${_mslug6_symbols} ${_mslug6_hle_defs} ${_mslug6_bin} ${_splitter}
  COMMENT "Translating Metal Slug 6 and splitting the unit"
  VERBATIM)

# Only the guarded Nindows2 idle call chain can return to the dispatcher without unwinding.
set(_hook_warning ${DREAM_ROOT}/tools/hook_mslug6_warning_idle.py)
set(_idle_input ${_gen}/mslug6_part_00.cpp)
set(_idle_unit ${_gen}/mslug6_part_00_warning.cpp)
add_custom_command(
  OUTPUT ${_idle_unit}
  COMMAND ${Python3_EXECUTABLE} ${_hook_warning} ${_idle_input} ${_idle_unit}
  DEPENDS ${_hook_warning} ${_idle_input}
  COMMENT "Adding Metal Slug 6 warning idle return guards"
  VERBATIM)

# Add map archive preloading and warning countdown markers to the gameplay shard.
set(_hook_preload ${DREAM_ROOT}/tools/hook_mslug6_map_preload.py)
set(_hook_sprites ${DREAM_ROOT}/tools/hook_mslug6_sprite_draws.py)
set(_map_input ${_gen}/mslug6_part_07.cpp)
set(_map_unit ${_gen}/mslug6_part_07_preload.cpp)
add_custom_command(
  OUTPUT ${_map_unit}
  COMMAND ${Python3_EXECUTABLE} ${_hook_preload} ${_map_input} ${_map_unit}
  COMMAND ${Python3_EXECUTABLE} ${_hook_sprites} ${_map_unit}
  DEPENDS ${_hook_preload} ${_hook_warning} ${_hook_sprites} ${_map_input}
  COMMENT "Adding the Metal Slug 6 map archive preload hooks"
  VERBATIM)

set(_hook_hud ${DREAM_ROOT}/tools/hook_mslug6_hud.py)
set(_hud_input ${_gen}/mslug6_part_03.cpp)
set(_hud_unit ${_gen}/mslug6_part_03_hud.cpp)
add_custom_command(
  OUTPUT ${_hud_unit}
  COMMAND ${Python3_EXECUTABLE} ${_hook_hud} ${_hud_input} ${_hud_unit}
  DEPENDS ${_hook_hud} ${_hud_input}
  COMMENT "Separating the Metal Slug 6 credit and difficulty displays"
  VERBATIM)

set(_hook_brightness ${DREAM_ROOT}/tools/hook_mslug6_maximum_brightness.py)
set(_hook_arcade ${DREAM_ROOT}/tools/hook_mslug6_arcade_settings.py)
set(_arcade_input ${_gen}/mslug6_part_04.cpp)
set(_arcade_unit ${_gen}/mslug6_part_04_arcade.cpp)
add_custom_command(
  OUTPUT ${_arcade_unit}
  COMMAND ${Python3_EXECUTABLE} ${_hook_arcade} ${_arcade_input} ${_arcade_unit}
  DEPENDS ${_hook_arcade} ${_hook_brightness} ${_arcade_input}
  COMMENT "Adding the Metal Slug 6 credit settings and Rush gauge hooks"
  VERBATIM)

set(_brightness_input ${_gen}/mslug6_part_14.cpp)
set(_brightness_unit ${_gen}/mslug6_part_14_brightness.cpp)
add_custom_command(
  OUTPUT ${_brightness_unit}
  COMMAND ${Python3_EXECUTABLE} ${_hook_brightness} ${_brightness_input} ${_brightness_unit}
  DEPENDS ${_hook_brightness} ${_brightness_input}
  COMMENT "Adding the Metal Slug 6 logo brightness hook"
  VERBATIM)
string(REPLACE "${_idle_input}" "${_idle_unit}" _boot_parts "${_part_units}")
string(REPLACE "${_map_input}" "${_map_unit}" _boot_parts "${_boot_parts}")
string(REPLACE "${_hud_input}" "${_hud_unit}" _boot_parts "${_boot_parts}")
string(REPLACE "${_arcade_input}" "${_arcade_unit}" _boot_parts "${_boot_parts}")
string(REPLACE "${_brightness_input}" "${_brightness_unit}" _boot_parts "${_boot_parts}")

option(DREAM_WIN32_GUI "Build mslug6_boot as a Windows GUI executable without a console window" OFF)

add_executable(mslug6_boot
  mslug6_main.cpp
  settings/arcade_settings.cpp
  rom_setup.cpp
  patches/debug_menu.cpp
  patches/loading_optimization.cpp
  patches/maximum_brightness.cpp
  patches/remove_overscan_bars.cpp
  patches/stage_2_boss_sky.cpp
  patches/section_112.cpp
  ${_boot_parts}
  ${_reloc_units})
target_include_directories(mslug6_boot SYSTEM PRIVATE
  ${DREAM_ROOT}/third_party/libchdr/deps/miniz-3.1.2)
target_link_libraries(mslug6_boot PRIVATE dream::boot dream::translator mslug6_native miniz)
dream_target_defaults(mslug6_boot)
if(TARGET dream::render_window)
  target_sources(mslug6_boot PRIVATE render/sprite_draws.cpp)
  if(DREAM_WINDOWS_THUNK AND (DREAM_VULKAN_DX11 OR DREAM_XP_WINDOW))
    if(NOT TARGET SDL3::SDL3-shared)
      message(FATAL_ERROR "The Windows compatibility package requires shared SDL3")
    endif()
    add_custom_command(TARGET mslug6_boot POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:SDL3::SDL3-shared>"
              "$<TARGET_FILE_DIR:mslug6_boot>/SDL3.dll"
      COMMAND ${Python3_EXECUTABLE} "${DREAM_ROOT}/tools/check_windows_imports.py" ${DREAM_WINDOWS_COMPAT}
              "$<TARGET_FILE:mslug6_boot>" "$<TARGET_FILE_DIR:mslug6_boot>/SDL3.dll"
      VERBATIM)
  endif()
endif()
if(WIN32 AND DREAM_WIN32_GUI)
  set_target_properties(mslug6_boot PROPERTIES WIN32_EXECUTABLE TRUE)
  if(MSVC)
    target_link_options(mslug6_boot PRIVATE /ENTRY:mainCRTStartup)
  endif()
endif()
if(NOT MSVC)
  set_source_files_properties(${_boot_parts} PROPERTIES COMPILE_OPTIONS "-O1")
endif()

