@echo off
rem Run Metal Slug 6 from the clean rebuild. Build it first with scripts\build-msvc.cmd.
rem
rem   run-mslug6.cmd                 windowed, audio on
rem   run-mslug6.cmd --no-audio      headless sound off (still records with --wav)
rem   run-mslug6.cmd --max-frames 600 --press coin@100,start@200
setlocal
cd /d "%~dp0.."
if not exist "build\games\mslug6\mslug6_boot.exe" (
  echo [run] build\games\mslug6\mslug6_boot.exe is missing: run scripts\build-msvc.cmd first 1>&2
  exit /b 1
)
build\games\mslug6\mslug6_boot.exe --config games\mslug6\mslug6.toml %*
exit /b %errorlevel%
