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
option(AW_MINGW_WIN7 "Use the MinGW Windows 7 platform settings for a static build" OFF)
# Prefer embedded AOT on toolchains that can pack the translated COFF objects.
# An explicit cache setting always takes precedence, including on reconfigure.
set(_aw_dll_default OFF)
if(MINGW AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$" AND CMAKE_GENERATOR STREQUAL "Ninja")
  set(_aw_dll_default ON)
endif()
option(AW_FRAMEWORK_DLL "Build framework.dll with an embedded or external compressed AOT program" ${_aw_dll_default})
option(AW_EXTERNAL_AOT "Load a replaceable data/core.aot beside the game-specific framework" OFF)
if(AW_EXTERNAL_AOT AND NOT AW_FRAMEWORK_DLL)
  message(FATAL_ERROR "AW_EXTERNAL_AOT requires AW_FRAMEWORK_DLL=ON")
endif()
option(AW_TUNED_RAM_STORES "Use architecture-specific rollback store paths" ${AW_FRAMEWORK_DLL})
if(AW_TUNED_RAM_STORES)
  add_compile_definitions(AW_TUNED_RAM_STORES=1)
endif()
if(AW_FRAMEWORK_DLL AND NOT CMAKE_GENERATOR STREQUAL "Ninja")
  message(FATAL_ERROR "Building framework.dll requires single-config Ninja")
endif()

set(AW_MINGW_BUILD OFF)
if(AW_MINGW_WIN7 OR AW_FRAMEWORK_DLL)
  set(AW_MINGW_BUILD ON)
endif()

# Keep the original option name for existing build directories and packaging scripts.
option(DREAM_VULKAN_DX11 "Build the switchable Vulkan, D3D11, D3D9Ex and OpenGL window on Windows" OFF)
option(DREAM_WINDOWS_DX_GL "Switchable Direct3D 11, Direct3D 9Ex, Direct3D 9 and OpenGL (x86)" OFF)
if(DREAM_VULKAN_DX11 OR DREAM_WINDOWS_DX_GL)
  if(NOT WIN32 OR NOT DREAM_RENDERER OR DREAM_DX11 OR (NOT MSVC AND NOT AW_MINGW_BUILD))
    message(FATAL_ERROR "Select one switchable Windows renderer with MSVC or MinGW")
  endif()
  if((DREAM_VULKAN_DX11 AND NOT CMAKE_SIZEOF_VOID_P EQUAL 8) OR
     (DREAM_WINDOWS_DX_GL AND NOT CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "Select DREAM_VULKAN_DX11 on x64 or DREAM_WINDOWS_DX_GL on x86")
  endif()
endif()
if(DREAM_DX11 AND (NOT DREAM_RENDERER OR NOT WIN32))
  message(FATAL_ERROR "DREAM_DX11 requires a Windows build with DREAM_RENDERER enabled")
endif()
# Keep P2P enabled in MS6 desktop releases. A headless SDK build can opt in.
set(_netplay_default OFF)
if(WIN32 AND DREAM_RENDERER AND (MSVC OR AW_MINGW_BUILD)
    AND (DREAM_VULKAN_DX11 OR DREAM_WINDOWS_DX_GL OR DREAM_DX11 OR DREAM_WINDOWS_COMPAT STREQUAL "xp"))
  set(_netplay_default ON)
endif()
option(DREAM_NETPLAY "Build rollback diagnostics and P2P play for supported games" ${_netplay_default})
option(DREAM_RUNTIME_INTERPRETER "Interpret missing SH-4 calls and resumptions" OFF)
if(DREAM_DEV_INTERPRETER)
  set(DREAM_RUNTIME_INTERPRETER ON)
endif()
if(AW_MINGW_BUILD)
  if(NOT MINGW OR NOT CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang)$" OR
     (DREAM_RENDERER AND NOT (DREAM_DX11 OR DREAM_VULKAN_DX11 OR DREAM_WINDOWS_DX_GL)))
    message(FATAL_ERROR "Use MinGW GCC or Clang and a supported Windows renderer or headless mode")
  endif()
  execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -dumpmachine
    OUTPUT_VARIABLE _triple OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
  if(_triple MATCHES "^i[3-6]86-")
    add_compile_options(-msse2 -mfpmath=sse)
    # Keep the continuation on one host stack across all i686 toolchains.
    add_compile_definitions(AW_AOT_DISPATCH_SLICE=1)
  elseif(NOT _triple MATCHES "^x86_64-")
    message(FATAL_ERROR "Unsupported MinGW target: ${_triple}")
  endif()
  add_compile_definitions(NOMINMAX _WIN32_WINNT=0x0601 WINVER=0x0601)
  add_link_options(-Wl,--major-subsystem-version,6,--minor-subsystem-version,1)
  add_link_options(-static)
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # Preserve the user's ASCII junction. Resolving it to the underlying
    # Unicode path can make the MinGW linker lose the CRT startup objects.
    add_link_options(-no-canonical-prefixes)
    if(CMAKE_GENERATOR STREQUAL "Ninja")
      # GCC can resolve an ASCII junction back to UTF-8 paths in .d files.
      # An ANSI Ninja otherwise reports every header missing on every launch.
      execute_process(COMMAND "${CMAKE_MAKE_PROGRAM}" -t wincodepage
        OUTPUT_VARIABLE _ninja_encoding ERROR_QUIET)
      if(_ninja_encoding MATCHES "ANSI")
        find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
        set(CMAKE_C_COMPILER_LAUNCHER
            "${Python3_EXECUTABLE};-I;-B;${DREAM_ROOT}/tools/aot/depfile.py")
        set(CMAKE_CXX_COMPILER_LAUNCHER "${CMAKE_C_COMPILER_LAUNCHER}")
      endif()
    endif()
  endif()
endif()
if(DREAM_NETPLAY AND NOT AW_MINGW_BUILD AND (NOT WIN32 OR NOT MSVC OR NOT MSVC_CXX_ARCHITECTURE_ID MATCHES "^(x64|X86)$"))
  message(FATAL_ERROR "DREAM_NETPLAY requires Windows x64 or x86 MSVC or MinGW")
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
