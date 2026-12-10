# Package a Windows release of Metal Slug 6 into dist/MetalSlug6/.
# Contains NO ROMs, BIOS, or original game assets.
param(
    [string]$BuildDir = "build-win",
    [string]$OutDir = "dist\MetalSlug6"
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$ExeSrc = Join-Path $RepoRoot "$BuildDir\src\game\mslug6_boot.exe"
$SdlSrc = Join-Path $RepoRoot "$BuildDir\src\game\SDL3.dll"
if (!(Test-Path $SdlSrc)) {
    $SdlSrc = Join-Path $RepoRoot "third_party\win-deps\sdl3\SDL3-3.4.22\lib\x64\SDL3.dll"
}
$Dest = Join-Path $RepoRoot $OutDir

if (!(Test-Path $ExeSrc)) {
    throw "Executable not found: $ExeSrc (build mslug6_boot first)"
}
if (!(Test-Path $SdlSrc)) {
    throw "SDL3.dll not found: $SdlSrc"
}

if (Test-Path $Dest) {
    Remove-Item -Recurse -Force $Dest
}
New-Item -ItemType Directory -Force -Path (Join-Path $Dest "data") | Out-Null

Copy-Item $ExeSrc (Join-Path $Dest "MetalSlug6.exe")
Copy-Item $SdlSrc (Join-Path $Dest "SDL3.dll")

$Readme = @"
Metal Slug 6 (Atomiswave)
=========================

How to Run:
1. Place your legally obtained MAME mslug6.zip (or the 5 raw ROM chip files:
   ax3001p01.fmem1, ax3001m01.mrom1 - ax3004m01.mrom4) into the "data" folder
   next to MetalSlug6.exe.
2. Launch MetalSlug6.exe.
   - On first launch, it automatically verifies CRC32, extracts and decrypts
     the ROM payload, and removes the source mslug6.zip archive.
   - If no ROM is found, a prompt will appear; place the ROM and click Confirm.

BIOS flash and TEST settings are stored in data/nvram/. Existing images in
data/save/ are read when their counterparts in data/nvram/ are missing.
Open Tab and choose Arcade Settings to edit game and system options or Free Play.

Default Controls (customizable via the in-game menu, saved to data/config.toml):
- Menu: Tab (Language can be switched between English / 简体中文 / 繁體中文)
- Pause: ~
- Show FPS: F10
- Coin: 5 (1P) / 6 (2P)
- Start: 1 (1P) / 2 (2P)
- 1P Movement / Buttons 1-6: WASD / J K L U I O

Note: This package contains NO copyrighted ROMs, BIOS, or game assets.
"@
Set-Content -Path (Join-Path $Dest "README.txt") -Value $Readme -Encoding UTF8

$ImGuiLic = Join-Path $RepoRoot "third_party\imgui\LICENSE.txt"
if (Test-Path $ImGuiLic) {
    Copy-Item $ImGuiLic (Join-Path $Dest "LICENSE-imgui.txt")
}

Write-Host "Release package ready at: $Dest"
Get-ChildItem $Dest | Select-Object Name, Length
