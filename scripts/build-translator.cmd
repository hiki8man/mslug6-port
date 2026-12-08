@echo off
rem Build dream-translate only, in its own build directory: translator experiments (timing, emitter
rem changes) must not race the game build in build/.
setlocal
set VSLANG=1033
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
set "CMAKE_EXE=C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "NINJA_EXE=C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
cd /d "%~dp0.."
"%CMAKE_EXE%" -S . -B build-t -G Ninja -DCMAKE_MAKE_PROGRAM="%NINJA_EXE%" ^
  -DCMAKE_BUILD_TYPE=Release -DDREAM_BUILD_TESTS=OFF -DDREAM_RENDERER=OFF -DDREAM_WERROR=OFF >nul
if errorlevel 1 exit /b 1
"%CMAKE_EXE%" --build build-t --target dream-translate --parallel 8
exit /b %errorlevel%
