# The release window uses the static CRT and resolves newer Win32 calls through
# YY-Thunks. Keep other hosts and native developer builds dependency-free.
set(_compat_default native)
if(MSVC AND DREAM_VULKAN_DX11 AND MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64")
  set(_compat_default win7)
endif()
set(DREAM_WINDOWS_COMPAT "${_compat_default}" CACHE STRING "Minimum Windows release (native, win7 or xp)")
set_property(CACHE DREAM_WINDOWS_COMPAT PROPERTY STRINGS native win7 xp)
if(DREAM_WINDOWS_COMPAT STREQUAL "native")
  return()
endif()
if(NOT MSVC OR NOT WIN32)
  message(FATAL_ERROR "Windows compatibility builds require MSVC on Windows")
endif()
if(DREAM_WINDOWS_COMPAT STREQUAL "win7" AND MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64")
  set(_thunk x64/YY_Thunks_for_Win7.obj)
  set(DREAM_WINDOWS_VERSION 6.01)
elseif(DREAM_WINDOWS_COMPAT STREQUAL "xp" AND MSVC_CXX_ARCHITECTURE_ID STREQUAL "X86")
  if(DREAM_VULKAN_DX11 OR DREAM_DX11)
    message(FATAL_ERROR "The XP build selects its own drivers. Turn off DREAM_VULKAN_DX11 and DREAM_DX11.")
  endif()
  set(DREAM_XP_WINDOW ${DREAM_RENDERER})
  set(_thunk x86/YY_Thunks_for_WinXP.obj)
  set(DREAM_WINDOWS_VERSION 5.01)
  add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/arch:SSE2>)
else()
  message(FATAL_ERROR "DREAM_WINDOWS_COMPAT must be native, win7 (x64), or xp (x86)")
endif()

include(FetchContent)
# Offline builds can set FETCHCONTENT_SOURCE_DIR_YY_THUNKS to the unpacked package.
FetchContent_Declare(yy_thunks
  URL https://api.nuget.org/v3-flatcontainer/yy-thunks/1.2.3/yy-thunks.1.2.3.nupkg
  DOWNLOAD_NAME yy-thunks.zip
  URL_HASH SHA256=b6bd2e5cb854c4c822b1ceec46a14f8e9af7dc017d0d24e142ec2b6183d95685
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(yy_thunks)
set(DREAM_WINDOWS_THUNK "${yy_thunks_SOURCE_DIR}/build/native/objs/${_thunk}")
if(NOT EXISTS "${DREAM_WINDOWS_THUNK}")
  message(FATAL_ERROR "Missing YY-Thunks object: ${DREAM_WINDOWS_THUNK}")
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
message(STATUS "Windows compatibility: ${DREAM_WINDOWS_COMPAT}, static CRT + YY-Thunks")
