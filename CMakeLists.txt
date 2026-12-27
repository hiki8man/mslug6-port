cmake_minimum_required(VERSION 3.24)
project(aw_recomp VERSION 0.1.0 LANGUAGES C CXX)

# One Atomiswave game per checkout.
set(DREAM_ROOT ${CMAKE_CURRENT_SOURCE_DIR} CACHE INTERNAL "project source root")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(DREAM_DEV_INTERPRETER
  "Build SH-4 developer tracing and replay tools (also enables runtime fallback)." OFF)
option(DREAM_BUILD_TESTS "Build unit tests and register them with CTest" ON)
option(DREAM_WERROR "Treat warnings as errors in project targets" ON)
option(DREAM_RENDERER
  "Build the SDL3 window and chosen graphics backend." ON)
option(DREAM_EXTRA_FILTERS
  "Show extra sprite filters (LinearSoftening, ScaleNx+, xBRZ) in the Video menu" ON)
option(DREAM_NATIVE_SCALE
  "Render Original mode at native 1x (640x480) and upscale linearly instead of integer-step internal scaling" OFF)
option(DREAM_DX11 "Use Direct3D 11 instead of Vulkan for the Windows build" OFF)
# Keep the original option name for existing build directories and packaging scripts.
option(DREAM_VULKAN_DX11 "Build the switchable Vulkan, D3D11, D3D9Ex and OpenGL window on Windows" OFF)
if(DREAM_VULKAN_DX11 AND (NOT MSVC OR NOT WIN32 OR NOT DREAM_RENDERER OR DREAM_DX11))
  message(FATAL_ERROR "DREAM_VULKAN_DX11 requires Windows MSVC and DREAM_RENDERER")
endif()
if(DREAM_DX11 AND (NOT DREAM_RENDERER OR NOT WIN32))
  message(FATAL_ERROR "DREAM_DX11 requires a Windows build with DREAM_RENDERER enabled")
endif()
# Enable P2P in the Windows release and DX11 configurations. Leave the
# generic, optional Vulkan probe usable without a desktop SDK.
set(_netplay_default OFF)
if(WIN32 AND MSVC AND MSVC_CXX_ARCHITECTURE_ID MATCHES "^(x64|X86)$" AND DREAM_RENDERER
    AND (DREAM_VULKAN_DX11 OR DREAM_DX11 OR DREAM_WINDOWS_COMPAT STREQUAL "xp"))
  set(_netplay_default ON)
endif()
option(DREAM_NETPLAY "Build rollback diagnostics and P2P play for supported games" ${_netplay_default})
option(DREAM_RUNTIME_INTERPRETER "Interpret missing SH-4 calls and resumptions" OFF)
if(DREAM_DEV_INTERPRETER)
  set(DREAM_RUNTIME_INTERPRETER ON)
endif()
if(DREAM_NETPLAY AND (NOT WIN32 OR NOT MSVC OR NOT MSVC_CXX_ARCHITECTURE_ID MATCHES "^(x64|X86)$"))
  message(FATAL_ERROR "DREAM_NETPLAY requires Windows x64 or x86 MSVC")
endif()
if(DREAM_NETPLAY AND DREAM_WIN32_GUI AND NOT DREAM_RENDERER)
  message(FATAL_ERROR "The headless netplay driver requires a console entry point")
endif()

include(cmake/WindowsCompat.cmake)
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
  set(MINIZ_DEFLATE_APIS ON)
  set(MINIZ_STDIO ON)
  add_subdirectory(third_party/libchdr)
endfunction()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libchdr/CMakeLists.txt")
  dream_add_libchdr()
else()
  message(FATAL_ERROR "third_party/libchdr is empty: run `git submodule update --init --recursive`")
endif()


# toml++ (MIT, third_party/tomlplusplus): configuration file parser (header-only).
add_library(dream_toml INTERFACE)
target_include_directories(dream_toml SYSTEM INTERFACE ${DREAM_ROOT}/third_party/tomlplusplus)
target_compile_definitions(dream_toml INTERFACE TOML_EXCEPTIONS=0)
add_library(dream::toml ALIAS dream_toml)

add_subdirectory(translator)
add_subdirectory(framework)
option(AW_BUILD_GAME "Build the single game in game/ when present" ON)
if(PROJECT_IS_TOP_LEVEL AND AW_BUILD_GAME AND EXISTS "${DREAM_ROOT}/game/CMakeLists.txt")
  add_subdirectory(game)
endif()

if(DREAM_BUILD_TESTS)
  add_subdirectory(tests)
endif()

message(STATUS "aw-recomp ${PROJECT_VERSION}: runtime interpreter ${DREAM_RUNTIME_INTERPRETER}, dev tools ${DREAM_DEV_INTERPRETER}, "
               "tests ${DREAM_BUILD_TESTS}, renderer ${DREAM_RENDERER}, "
               "host ${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_PROCESSOR}")
