# Package the configured game. Never copy local/rom, NVRAM, or other user files.
param(
    [ValidateNotNullOrEmpty()]
    [string]$BuildDir = "build-win",
    [ValidateNotNullOrEmpty()]
    [string]$OutDir
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$BuildDir = [IO.Path]::GetFullPath([IO.Path]::Combine($RepoRoot, $BuildDir))
$GameDir = Join-Path $BuildDir 'game'
$Manifest = Join-Path $GameDir 'profile\project.json'
if (!(Test-Path -LiteralPath $Manifest -PathType Leaf)) {
    throw "Missing $Manifest. Configure and build the game first."
}
$Game = Get-Content -LiteralPath $Manifest -Raw -Encoding UTF8 | ConvertFrom-Json
if ($Game.id -isnot [string] -or $Game.id -cnotmatch '\A[a-z][a-z0-9_]*\z' -or
    $Game.executable -isnot [string] -or $Game.executable -cnotmatch '\A[A-Za-z0-9_-]+\z' -or
    $Game.executable -match '\A(CON|AUX|PRN|NUL|COM[1-9]|LPT[1-9])\z' -or
    $Game.title -isnot [string] -or [string]::IsNullOrWhiteSpace($Game.title)) {
    throw "Invalid id, executable or title in $Manifest"
}
$Target = "$($Game.id)_boot"
$ExeName = "$($Game.executable).exe"
$cache = Join-Path $BuildDir 'CMakeCache.txt'
$compat = if (Test-Path -LiteralPath $cache) {
    (Select-String -LiteralPath $cache -Pattern '^DREAM_WINDOWS_COMPAT:STRING=(win7|xp)$' |
        Select-Object -First 1 -ExpandProperty Line) -replace '^.*=', ''
}
if (!$PSBoundParameters.ContainsKey('OutDir')) {
    $OutDir = Join-Path 'dist' $Game.executable
    if ($compat -eq 'xp') { $OutDir += '-x86' }
}
$Dest = [IO.Path]::GetFullPath([IO.Path]::Combine($RepoRoot, $OutDir))
$ExeSrc = Join-Path $GameDir "$Target.exe"
if (!(Test-Path -LiteralPath $ExeSrc -PathType Leaf)) {
    $ExeSrc = Join-Path $GameDir "Release\$Target.exe"
}
if (!(Test-Path -LiteralPath $ExeSrc -PathType Leaf)) {
    throw "Cannot find $Target.exe in $GameDir or its Release directory. Build $Target first."
}
$SdlSrc = Join-Path (Split-Path -Parent $ExeSrc) 'SDL3.dll'
if (!(Test-Path -LiteralPath $SdlSrc -PathType Leaf)) {
    throw "Build the windowed target with shared SDL3 or place its matching SDL3.dll next to $ExeSrc."
}

# A previous release may already contain a player's dumps, config and save files.
if ((Test-Path -LiteralPath $Dest) -and
    (!(Test-Path -LiteralPath $Dest -PathType Container) -or
     (Get-ChildItem -LiteralPath $Dest -Force | Select-Object -First 1))) {
    throw "Output directory is not empty: $Dest. Use a fresh -OutDir to protect existing files."
}
[IO.Directory]::CreateDirectory((Join-Path $Dest 'data')) | Out-Null

Copy-Item -LiteralPath $ExeSrc -Destination (Join-Path $Dest $ExeName)
Copy-Item -LiteralPath $SdlSrc -Destination (Join-Path $Dest 'SDL3.dll')
foreach ($Name in @('LICENSE', 'THIRD_PARTY_NOTICES.md', 'notices\THIRD_PARTY_LICENSES.txt')) {
    $TargetPath = Join-Path $Dest $Name
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($TargetPath))
    Copy-Item -LiteralPath (Join-Path $RepoRoot $Name) -Destination $TargetPath
}

$Heading = "$($Game.title) (Atomiswave)"
$Readme = @"
$Heading
$('=' * $Heading.Length)

How to Run:
1. Place a ZIP archive of your own lawful cartridge dump or the individual
   chip files into the "data" folder next to $ExeName.
2. Launch $ExeName.
   - On first launch, it verifies the files and prepares them for play. If you
     supply a ZIP archive, the launcher removes it after successful preparation.
   - If the files are missing, place your dump in "data" and click Confirm.

BIOS flash and TEST settings are stored in data/nvram/. Existing images in
data/save/ are read when their counterparts in data/nvram/ are missing.
Open Tab and choose Arcade Settings to edit game and system options or Free Play.
In Input Settings, open Game Input and choose an Input Device for each player.
Both players can share the keyboard. Each controller belongs to one player.
Use Guide or press both sticks together to open the menu on a standard gamepad.

Window shortcuts
- F11 or Alt+Enter toggles borderless fullscreen.
- Ctrl+F11 saves a diagnostic frame capture.

Default Controls (customizable via the in-game menu, saved to data/config.toml):
- Menu: Tab (Language can be switched between English / 简体中文 / 繁體中文)
- Pause: ~
- Show FPS: F10
- Screenshot: F12
- Coin: 5 (1P) / 6 (2P)
- Start: 1 (1P) / 2 (2P)
- 1P Movement / Buttons 1-6: WASD / J K L U I O

Use your own lawful cartridge dump. Game data and personal saves are not included.
This build uses Atomiswave Recomp, based on dream-recomp.
https://github.com/phobos665/dream-recomp
See LICENSE, THIRD_PARTY_NOTICES.md and notices/THIRD_PARTY_LICENSES.txt.
"@
if ((Test-Path -LiteralPath $cache) -and
    (Select-String -LiteralPath $cache -Pattern '^DREAM_NETPLAY:BOOL=ON$' -Quiet)) {
    $Readme += @"


P2P Play
Press Tab and choose P2P Play.
The host creates a room and shares the displayed UDP port (default 10086).
The guest enters the host's IPv4 address and port. Both players select Ready.
Use a trusted peer. Each player needs their own matching game data.
Matches use a temporary board and leave personal NVRAM files untouched.
"@
}
Set-Content -LiteralPath (Join-Path $Dest "README.txt") -Value $Readme -Encoding UTF8

$ImGuiLic = Join-Path $RepoRoot "third_party\imgui\LICENSE.txt"
Copy-Item -LiteralPath (Join-Path $RepoRoot "third_party\SDL_GameControllerDB\LICENSE") `
    -Destination (Join-Path $Dest "LICENSE-SDL_GameControllerDB.txt")
if (Test-Path -LiteralPath $ImGuiLic -PathType Leaf) {
    Copy-Item -LiteralPath $ImGuiLic -Destination (Join-Path $Dest "LICENSE-imgui.txt")
}
if ($compat) {
    Copy-Item -LiteralPath (Join-Path $RepoRoot "third_party\YY-Thunks-LICENSE.txt") `
        -Destination (Join-Path $Dest "LICENSE-YY-Thunks.txt")
}

Write-Host "Release package ready at: $Dest"
Get-ChildItem -LiteralPath $Dest | Select-Object Name, Length
