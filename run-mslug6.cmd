@echo off
rem Launch the Metal Slug 6 port with a window.
rem
rem WASD or arrows move. J/K/L/U/I/O send arcade Buttons 1-6 in order.
rem The top-row 1 starts P1, 5 inserts a coin, F2 is Service, and F3 is Test.
rem Escape closes the window.
rem
rem The console stays open behind the window so a failure (missing cart data, missing SDL3.dll)
rem is readable instead of the window vanishing.
cd /d "%~dp0"
"build-win\games\mslug6\mslug6_boot.exe" --config "games\mslug6\mslug6.toml" --window %*
if errorlevel 1 pause
