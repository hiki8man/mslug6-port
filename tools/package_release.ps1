# Package a Windows release of Metal Slug 6 into dist/MetalSlug6/.
# Contains NO ROMs, BIOS, or original game assets.
param(
    [string]$BuildDir = "build-win",
    [string]$OutDir = "dist\MetalSlug6"
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$cache = Join-Path $RepoRoot "$BuildDir\CMakeCache.txt"
$compat = if (Test-Path -LiteralPath $cache) {
    (Select-String -LiteralPath $cache -Pattern '^DREAM_WINDOWS_COMPAT:STRING=(win7|xp)$' |
        Select-Object -First 1 -ExpandProperty Line) -replace '^.*=', ''
}
if ($compat -eq 'xp' -and !$PSBoundParameters.ContainsKey('OutDir')) {
    $OutDir = 'dist\MetalSlug6-x86'
}
$ExeSrc = Join-Path $RepoRoot "$BuildDir\src\game\mslug6_boot.exe"
$SdlSrc = Join-Path $RepoRoot "$BuildDir\src\game\SDL3.dll"
if (!$compat -and !(Test-Path $SdlSrc)) {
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
1. Place a ZIP archive of your own lawful cartridge dump or the individual
   chip files into the "data" folder next to MetalSlug6.exe.
2. Launch MetalSlug6.exe.
   - On first launch, it verifies the files and prepares them for play. If you
     supply a ZIP archive, the launcher removes it after successful preparation.
   - If the files are missing, place your dump in "data" and click Confirm.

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
if ($compat) {
    Copy-Item -LiteralPath (Join-Path $RepoRoot "third_party\YY-Thunks-LICENSE.txt") `
        -Destination (Join-Path $Dest "LICENSE-YY-Thunks.txt")
}

Write-Host "Release package ready at: $Dest"
Get-ChildItem $Dest | Select-Object Name, Length
