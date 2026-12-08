@echo off
rem Syntax-check the Atomiswave module without the rest of the build (fast, no build dir needed).
rem   scripts\check-aw.cmd
setlocal
set VSLANG=1033
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cd /d "%~dp0.."
if not exist build\aw-check mkdir build\aw-check
cl /nologo /TP /c /EHsc /std:c++20 /W4 /permissive- /Zc:preprocessor /utf-8 /DNOMINMAX ^
  /I. /Iruntime\include /Itranslator\include /Ithird_party\libchdr\include ^
  /Fobuild\aw-check\ ^
  aw\aw_rom_board.cpp aw\g1_dma.cpp aw\aw_flash.cpp aw\aw_board.cpp aw\aw_machine.cpp
exit /b %errorlevel%
