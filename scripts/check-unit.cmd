@echo off
rem Compile one pre-generated translation unit against this tree's runtime to check that the ABI
rem the generator targeted is the one the runtime provides. Development aid, not part of the build.
rem   scripts\check-unit.cmd <path to a generated .cpp>
setlocal
set VSLANG=1033
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cd /d "%~dp0.."
if not exist build\unit-check mkdir build\unit-check
cl /nologo /TP /c /EHsc /std:c++20 /W0 /permissive- /Zc:preprocessor /utf-8 /DNOMINMAX ^
  /I. /Iruntime\include /Itranslator\include /Ithird_party\libchdr\include ^
  /Fobuild\unit-check\ /Fo%~n1.obj %~1
exit /b %errorlevel%
