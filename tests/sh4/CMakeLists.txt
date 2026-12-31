# Translate the test programs at build time and run them (docs/emitter-design.md).
include(${CMAKE_CURRENT_SOURCE_DIR}/programs/programs.cmake)

set(_gen_dir ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${_gen_dir})
set(_gen_sources)
set(_gen_headers)
set(_program_table)
foreach(entry IN LISTS DREAM_SH4_PROGRAMS)
  string(REPLACE "|" ";" entry "${entry}")
  list(GET entry 0 name)
  list(GET entry 1 bin)
  list(GET entry 2 base)
  list(GET entry 3 specs)
  separate_arguments(spec_list UNIX_COMMAND "${specs}")
  set(fn_args)
  foreach(s IN LISTS spec_list)
    list(APPEND fn_args --function ${s})
  endforeach()
  set(src ${_gen_dir}/${name}.cpp)
  set(hdr ${_gen_dir}/${name}.h)
  if(NOT IS_ABSOLUTE "${bin}")
    set(bin ${CMAKE_CURRENT_SOURCE_DIR}/programs/${bin})
  endif()
  add_custom_command(
    OUTPUT ${src} ${hdr}
    COMMAND dream-translate emit --image ${bin} --base ${base}
            ${fn_args} --out ${src} --header ${hdr}
    DEPENDS dream-translate ${bin} ${CMAKE_CURRENT_SOURCE_DIR}/programs/programs.cmake
    COMMENT "Translating ${name}"
    VERBATIM)
  list(APPEND _gen_sources ${src})
  list(APPEND _gen_headers ${hdr})
  # The program name selects the first spec's function; every function is also selectable by its
  # own name (ENTRY:END:name), so one C unit can host many harness entries.
  list(GET spec_list 0 first_spec)
  string(REGEX REPLACE "^[^:]*:[^:]*:" "" entry_fn "${first_spec}")
  string(APPEND _program_table "    {\"${name}\", &dream::gen::${entry_fn}},\n")
  foreach(s IN LISTS spec_list)
    string(REGEX REPLACE "^[^:]*:[^:]*:" "" fn "${s}")
    if(NOT fn STREQUAL s AND NOT fn STREQUAL name)
      string(APPEND _program_table "    {\"${fn}\", &dream::gen::${fn}},\n")
    endif()
  endforeach()
endforeach()

# One umbrella header including every generated header.
set(_umbrella ${_gen_dir}/emitted_programs.h)
set(_umbrella_content "// Generated. Do not edit.\n#pragma once\n")
foreach(h IN LISTS _gen_headers)
  get_filename_component(hn ${h} NAME)
  string(APPEND _umbrella_content "#include \"${hn}\"\n")
endforeach()
# Program table for the runner: every program is linked at the same base, so the address-keyed
# function table cannot tell them apart; the runner selects the entry function by program name.
string(APPEND _umbrella_content "\nnamespace dream::gen {\nstruct Program {\n    const char* name;\n    void (*entry)(dream::sh4::Ctx&, dream::Memory&);\n};\ninline constexpr Program kPrograms[] = {\n${_program_table}};\n}  // namespace dream::gen\n")
file(WRITE ${_umbrella} "${_umbrella_content}")

add_executable(dream_emit_tests test_programs.cpp test_golden.cpp ${DREAM_ROOT}/framework/runtime/tests/test_main.cpp ${_gen_sources})
target_include_directories(dream_emit_tests PRIVATE ${_gen_dir})
target_compile_definitions(dream_emit_tests PRIVATE
  DREAM_SH4_PROGRAMS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/programs"
  DREAM_SH4_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
  DREAM_REPO_DIR="${DREAM_ROOT}")
target_include_directories(dream_emit_tests SYSTEM PRIVATE ${DREAM_ROOT}/third_party/doctest)
target_link_libraries(dream_emit_tests PRIVATE dream::runtime)
dream_target_defaults(dream_emit_tests)
if(DREAM_RUNTIME_INTERPRETER AND Python3_Interpreter_FOUND)
  # A synthetic loop, generated from a single list of words for both paths.
  set(_loop "${_gen_dir}/pipeline")
  add_custom_command(
    OUTPUT "${_loop}.cpp" "${_loop}.h" "${_loop}.bin"
    COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/programs/pipeline.py" "${_loop}.bin"
    COMMAND dream-translate emit --image "${_loop}.bin" --base 0x8c060000
            --function 0x8c060000:0x8c060014:pipeline_probe --out "${_loop}.cpp" --header "${_loop}.h"
    DEPENDS dream-translate "${CMAKE_CURRENT_SOURCE_DIR}/programs/pipeline.py"
    VERBATIM)
  target_sources(dream_emit_tests PRIVATE test_pipeline.cpp "${_loop}.cpp")
  target_compile_definitions(dream_emit_tests PRIVATE DREAM_PIPELINE_IMAGE="${_loop}.bin")
  if(DREAM_DEV_INTERPRETER)
    set(_bus "${_gen_dir}/replay_bus")
    add_custom_command(
      OUTPUT "${_bus}.cpp" "${_bus}.h" "${_bus}.bin"
      COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/programs/replay_bus.py" "${_bus}.bin"
      COMMAND dream-translate emit --image "${_bus}.bin" --base 0x8c070000 --replay-hooks
              --function 0x8c070000:0x8c070010:replay_bus
              --function 0x8c070010:0x8c070018:replay_pair
              --out "${_bus}.cpp" --header "${_bus}.h"
      DEPENDS dream-translate "${CMAKE_CURRENT_SOURCE_DIR}/programs/replay_bus.py"
      VERBATIM)
    target_sources(dream_emit_tests PRIVATE test_replay.cpp "${_bus}.cpp")
    target_compile_definitions(dream_emit_tests PRIVATE DREAM_REPLAY_IMAGE="${_bus}.bin")
  endif()
endif()
# Generated code is checked with the project's warning set; -Wconversion noise on the casts the
# emitter writes is intentional feedback, not something to silence.
add_test(NAME translator.programs COMMAND dream_emit_tests)

# Runner used by the differential harness (tools/oracle): same generated programs, JSON context dump.
add_executable(dream_sh4_runner runner.cpp ${_gen_sources})
target_include_directories(dream_sh4_runner PRIVATE ${_gen_dir})
target_link_libraries(dream_sh4_runner PRIVATE dream::runtime)
dream_target_defaults(dream_sh4_runner)
if(MSVC)
  set_source_files_properties(${_gen_sources} PROPERTIES COMPILE_OPTIONS "/wd4702")
endif()
