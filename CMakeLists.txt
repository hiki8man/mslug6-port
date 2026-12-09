cmake_minimum_required(VERSION 3.24)
project(mslug6_port VERSION 0.1.0 LANGUAGES C CXX)

# Metal Slug 6 (Atomiswave, ax3001) static recompilation port.
set(DREAM_ROOT ${CMAKE_CURRENT_SOURCE_DIR} CACHE INTERNAL "project source root")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(DREAM_DEV_INTERPRETER
  "Build the development-only SH-4 interpreter fallback. Never enabled in release builds." OFF)
option(DREAM_BUILD_TESTS "Build unit tests and register them with CTest" ON)
option(DREAM_WERROR "Treat warnings as errors in project targets" ON)
option(DREAM_RENDERER
  "Build the Vulkan renderer and SDL3 window. Needs the Vulkan SDK and SDL3." ON)

include(cmake/DreamTargetDefaults.cmake)

if(DREAM_BUILD_TESTS)
  enable_testing()
endif()

# libchdr (BSD-3) and its bundled miniz (MIT) for ZIP extraction and runtime support.
function(dream_add_libchdr)
  set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
  set(BUILD_SHARED_LIBS OFF)
  set(CHDR_WANT_TESTS OFF)
  set(INSTALL_STATIC_LIBS OFF)
  set(MINIZ_ARCHIVE_APIS ON)
  set(MINIZ_STDIO ON)
  add_subdirectory(third_party/libchdr)
endfunction()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libchdr/CMakeLists.txt")
  dream_add_libchdr()
else()
  message(FATAL_ERROR "third_party/libchdr is empty: run `git submodule update --init --recursive`")
endif()

add_subdirectory(src/runtime)

# toml++ (MIT, third_party/tomlplusplus): configuration file parser (header-only).
add_library(dream_toml INTERFACE)
target_include_directories(dream_toml SYSTEM INTERFACE ${DREAM_ROOT}/third_party/tomlplusplus)
target_compile_definitions(dream_toml INTERFACE TOML_EXCEPTIONS=0)
add_library(dream::toml ALIAS dream_toml)

add_subdirectory(src/render)
add_subdirectory(src/audio)
add_subdirectory(src/translator)

add_library(dream_boot_patches STATIC
  src/runtime/boot/patches/patches.cpp
  src/runtime/boot/patches/blood_violence.cpp
  src/runtime/boot/patches/debug_menu.cpp
  src/runtime/boot/patches/fast_cart_dma.cpp
  src/runtime/boot/patches/idle_skip.cpp
  src/runtime/boot/patches/maximum_brightness.cpp
  src/runtime/boot/patches/native_overrides.cpp
  src/runtime/boot/patches/remove_letterbox.cpp
  src/runtime/boot/patches/section_112.cpp
)
target_include_directories(dream_boot_patches PRIVATE ${DREAM_ROOT}/src)
target_link_libraries(dream_boot_patches PRIVATE dream::runtime dream::toml dream::translator)
dream_target_defaults(dream_boot_patches)

if(PROJECT_IS_TOP_LEVEL AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/game/CMakeLists.txt)
  add_subdirectory(src/game)
endif()

if(DREAM_BUILD_TESTS)
  add_subdirectory(tests)
endif()

message(STATUS "mslug6-port ${PROJECT_VERSION}: dev interpreter ${DREAM_DEV_INTERPRETER}, "
               "tests ${DREAM_BUILD_TESTS}, renderer ${DREAM_RENDERER}, "
               "host ${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_PROCESSOR}")
