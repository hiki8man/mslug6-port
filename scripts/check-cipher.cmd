call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0.."
cl /nologo /std:c++20 /EHsc /I. /Iruntime\include /Itranslator\include /Ithird_party\libchdr\include /Febuild\cipher_check.exe tools\cipher_check.cpp aw\aw_rom_board.cpp >nul
if errorlevel 1 exit /b 1
build\cipher_check.exe games\mslug6\cart
