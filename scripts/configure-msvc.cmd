@echo off
rem Configure the clean Metal Slug 6 rebuild (upstream dream-recomp + our Atomiswave devices).
rem
rem   configure-msvc.cmd            headless: no window, no sound
rem   configure-msvc.cmd window     Vulkan renderer + SDL3 audio from third_party\win-deps
rem
rem The window build uses the portable dependencies under third_party\win-deps:
rem   win-deps\vulkan\   Khronos Vulkan-Headers + vulkan-1.lib generated from System32\vulkan-1.dll
rem   win-deps\glslang\  glslangValidator plus glslc.exe
rem   win-deps\sdl3\     SDL3 devel package
rem Extra arguments are passed through to CMake.
setlocal
rem English MSVC diagnostics: CMake recognises /showIncludes by its English prefix
set VSLANG=1033
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
set "CMAKE_EXE=C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "NINJA_EXE=C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
if not defined PYTHON_EXE for /f "delims=" %%P in ('where.exe python.exe 2^>nul') do if not defined PYTHON_EXE set "PYTHON_EXE=%%P"
if not defined PYTHON_EXE (
  echo Python was not found. Set PYTHON_EXE to its full path.
  exit /b 1
)
cd /d "%~dp0.."
set "DEPS=%CD%\third_party\win-deps"

set "WINDOW_ARGS="
if /I "%~1"=="window" (
  shift
  if not exist "%DEPS%\vulkan\include\vulkan\vulkan.h" (
    echo [configure] missing %DEPS%\vulkan\include\vulkan\vulkan.h 1>&2
    exit /b 1
  )
  if not exist "%DEPS%\vulkan\vulkan-1.lib" (
    echo [configure] missing %DEPS%\vulkan\vulkan-1.lib 1>&2
    exit /b 1
  )
  if not exist "%DEPS%\glslang\glslc.exe" (
    echo [configure] missing %DEPS%\glslang\glslc.exe 1>&2
    exit /b 1
  )
  set "SDL3_ROOT="
  for /d %%D in ("%DEPS%\sdl3\SDL3-*") do set "SDL3_ROOT=%%~fD"
  if not defined SDL3_ROOT (
    echo [configure] no SDL3 devel package under %DEPS%\sdl3 1>&2
    exit /b 1
  )
  set "PATH=%DEPS%\glslang;%PATH%"
  set "WINDOW_ARGS=-DDREAM_RENDERER=ON -DVulkan_INCLUDE_DIR=%DEPS%\vulkan\include -DVulkan_LIBRARY=%DEPS%\vulkan\vulkan-1.lib -DVulkan_GLSLC_EXECUTABLE=%DEPS%\glslang -DSDL3_DIR=%SDL3_ROOT%\cmake -DCMAKE_PREFIX_PATH=%SDL3_ROOT%"
) else (
  set "WINDOW_ARGS=-DDREAM_RENDERER=OFF"
)

if not defined BUILD_DIR set "BUILD_DIR=build"
"%CMAKE_EXE%" -S . -B "%BUILD_DIR%" -G Ninja ^
  -DCMAKE_MAKE_PROGRAM="%NINJA_EXE%" ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DPython3_EXECUTABLE="%PYTHON_EXE%" ^
  -DDREAM_DEV_INTERPRETER=ON ^
  -DDREAM_WERROR=OFF ^
  -DCMAKE_DEPENDS_USE_COMPILER=OFF ^
  %WINDOW_ARGS% %*
exit /b %errorlevel%

