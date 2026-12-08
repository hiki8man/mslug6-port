@echo off
rem Build a target of the clean Metal Slug 6 rebuild. First run translates the program with
rem dream-translate, which takes minutes; later runs only rebuild what changed.
rem
rem   build-msvc.cmd [target] [extra cmake --build flags]
rem
rem The target defaults to mslug6_boot.
setlocal
rem English MSVC diagnostics: CMake recognises /showIncludes by its English prefix
set VSLANG=1033
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
set "CMAKE_EXE=C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "TARGET=%~1"
if "%TARGET%"=="" set "TARGET=mslug6_boot"
cd /d "%~dp0.."
if not defined BUILD_DIR set "BUILD_DIR=build"
"%CMAKE_EXE%" --build "%BUILD_DIR%" --target %TARGET% --parallel 20
exit /b %errorlevel%
