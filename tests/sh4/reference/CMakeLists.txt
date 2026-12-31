cmake_minimum_required(VERSION 3.24)
project(aw_sh4_reference LANGUAGES CXX)

# Keep the comparison independent of game preparation and production targets.
get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
include("${root}/cmake/DreamTargetDefaults.cmake")
set(runtime "${root}/framework/runtime")
set(reference "${root}/third_party/sh4_fpu_approx")
file(SHA256 "${reference}/sh4_fpu_approx.h" digest)
if(NOT digest STREQUAL "cc95d6a3ede9ab57b6f332fcec5dacc97cda16515699dcdcd4bcf4978c869d2f")
  message(FATAL_ERROR "Unexpected SH-4 model. Check third_party/sh4_fpu_approx/UPSTREAM.txt")
endif()

add_executable(aw_sh4_reference cases.cpp "${runtime}/src/fenv.cpp" "${runtime}/src/sh4/fsca.cpp")
target_include_directories(aw_sh4_reference PRIVATE "${runtime}/include")
target_include_directories(aw_sh4_reference SYSTEM PRIVATE "${reference}")
dream_target_defaults(aw_sh4_reference)
if(MINGW)
  # A paired run launches both executables with one PATH. Avoid cross-loading
  # the other toolchain's identically named runtime libraries.
  target_link_options(aw_sh4_reference PRIVATE -static)
endif()
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
  if(MSVC)
    target_compile_options(aw_sh4_reference PRIVATE /arch:SSE2)
  else()
    target_compile_options(aw_sh4_reference PRIVATE -msse2 -mfpmath=sse)
  endif()
endif()

enable_testing()
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
add_test(NAME sh4.reference COMMAND "${Python3_EXECUTABLE}"
  "${CMAKE_CURRENT_SOURCE_DIR}/compare.py" $<TARGET_FILE:aw_sh4_reference>)
