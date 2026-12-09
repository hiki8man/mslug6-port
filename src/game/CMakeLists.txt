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
target_include_directories(mslug6_native PUBLIC ${DREAM_ROOT}/src)
target_link_libraries(mslug6_native PUBLIC dream::runtime)
dream_target_defaults(mslug6_native)

if(NOT EXISTS ${_mslug6_bin})
  return()  # nobody's dump here: nothing to translate
endif()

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

# The 1-1-2 idle patch returns normally along this call chain to the SH-4 dispatcher.
# Instrument a second copy of the shard so changes to the guards only rebuild this unit.
set(_guard_calls ${DREAM_ROOT}/tools/guard_guest_calls.py)
set(_idle_input ${_gen}/mslug6_part_00.cpp)
set(_idle_unit ${_gen}/mslug6_part_00_idle.cpp)
add_custom_command(
  OUTPUT ${_idle_unit}
  COMMAND ${Python3_EXECUTABLE} ${_guard_calls} ${_idle_input} ${_idle_unit}
          8c01c64a:8c01c4b4 8c01c4dc:8c01c3cc 8c01c412:8c037778
  DEPENDS ${_guard_calls} ${_idle_input}
  COMMENT "Adding return guards for the Metal Slug 6 idle thread"
  VERBATIM)
set(_boot_parts ${_part_units})
list(REMOVE_ITEM _boot_parts ${_idle_input})
list(PREPEND _boot_parts ${_idle_unit})

# Let ADXF process a completed archive read before ADXF_GetPtStat polls the partition.
set(_archive_input ${_gen}/mslug6_part_07.cpp)
set(_archive_unit ${_gen}/mslug6_part_07_archive.cpp)
add_custom_command(
  OUTPUT ${_archive_unit}
  COMMAND ${Python3_EXECUTABLE} ${_guard_calls} ${_archive_input} ${_archive_unit}
          8c0d718a:8c0182c8 --before-hook dream::boot::poll_section_112_archive
  DEPENDS ${_guard_calls} ${_archive_input}
  COMMENT "Adding the Metal Slug 6 map archive poll hook"
  VERBATIM)
string(REPLACE "${_archive_input}" "${_archive_unit}" _boot_parts "${_boot_parts}")

option(DREAM_WIN32_GUI "Build mslug6_boot as a Windows GUI executable without a console window" OFF)

add_executable(mslug6_boot
  ${DREAM_ROOT}/src/runtime/boot/boot_main.cpp
  ${DREAM_ROOT}/src/runtime/boot/boot_cli.cpp
  ${DREAM_ROOT}/src/runtime/boot/boot_debug.cpp
  ${DREAM_ROOT}/src/runtime/boot/boot_diagnostics.cpp
  ${DREAM_ROOT}/src/runtime/boot/boot_machine.cpp
  ${DREAM_ROOT}/src/runtime/boot/boot_socd.cpp
  ${DREAM_ROOT}/src/runtime/boot/boot_video.cpp
  ${DREAM_ROOT}/src/runtime/boot/rom_setup.cpp
  ${_boot_parts}
  ${_reloc_units}
  ${DREAM_ROOT}/src/aw/aw_rom_board.cpp
  ${DREAM_ROOT}/src/aw/g1_dma.cpp
  ${DREAM_ROOT}/src/aw/aw_flash.cpp
  ${DREAM_ROOT}/src/aw/aw_board.cpp
  ${DREAM_ROOT}/src/aw/aw_machine.cpp
  ${DREAM_ROOT}/src/aw/aw_pad.cpp)
target_include_directories(mslug6_boot PRIVATE ${DREAM_ROOT}/src)
target_include_directories(mslug6_boot SYSTEM PRIVATE
  ${DREAM_ROOT}/third_party/libchdr/deps/miniz-3.1.2)
target_compile_definitions(mslug6_boot PRIVATE DREAM_MSLUG6_ROM_SETUP DREAM_MSLUG6_NATIVE)
target_link_libraries(mslug6_boot PRIVATE dream::runtime dream::translator dream_boot_patches mslug6_native miniz)
if(TARGET dream_render_vk)
  target_link_libraries(mslug6_boot PRIVATE dream::render_vk)
  target_compile_definitions(mslug6_boot PRIVATE DREAM_WITH_RENDERER)
endif()
if(TARGET dream_audio)
  target_link_libraries(mslug6_boot PRIVATE dream::audio)
  target_compile_definitions(mslug6_boot PRIVATE DREAM_WITH_AUDIO)
endif()
dream_target_defaults(mslug6_boot)
if(WIN32 AND DREAM_WIN32_GUI)
  set_target_properties(mslug6_boot PROPERTIES WIN32_EXECUTABLE TRUE)
  if(MSVC)
    target_link_options(mslug6_boot PRIVATE /ENTRY:mainCRTStartup)
  endif()
endif()
if(NOT MSVC)
  set_source_files_properties(${_boot_parts} PROPERTIES COMPILE_OPTIONS "-O1")
endif()

