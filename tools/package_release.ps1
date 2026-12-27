# Package the configured game. Never copy local/rom, NVRAM, or other user files.
param(
    [ValidateNotNullOrEmpty()]
    [string]$BuildDir = "build-win",
    [ValidateNotNullOrEmpty()]
    [string]$OutDir
)

$ErrorActionPreference = "Stop"

# Detect the build target from its PE header even for a cross build. The
# target architecture and the oldest supported Windows release are independent.
function Get-ReleaseArchitecture([string]$Path, [switch]$RequireDll) {
    $Reader = [IO.BinaryReader]::new([IO.File]::OpenRead($Path))
    try {
        if ($Reader.ReadUInt16() -ne 0x5A4D) { throw "Invalid executable header in $Path" }
        $Reader.BaseStream.Position = 0x3C
        $Reader.BaseStream.Position = $Reader.ReadUInt32()
        if ($Reader.ReadUInt32() -ne 0x4550) { throw "Invalid PE header in $Path" }
        $Machine = $Reader.ReadUInt16()
        if ($RequireDll) {
            $Reader.BaseStream.Position += 16  # COFF Characteristics
            if (!($Reader.ReadUInt16() -band 0x2000)) { throw "Expected a DLL in $Path" }
        }
        if ($Machine -eq 0x014C) { return 'x86' }
        if ($Machine -eq 0x8664) { return 'x64' }
        throw "Unsupported PE architecture in $Path"
    } finally {
        $Reader.Dispose()
    }
}

function Assert-ReleaseHash([string]$Path, [string]$Expected) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { throw "Missing $Path" }
    if ((Get-Item -LiteralPath $Path).Length -eq 0 -or
        (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash -ne $Expected) {
        throw "Build fingerprint mismatch for $Path. Rebuild the configured boot target."
    }
}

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
$Settings = @(if (Test-Path -LiteralPath $cache -PathType Leaf) {
    Get-Content -LiteralPath $cache -Encoding UTF8
})
$compat = $Settings -match '^DREAM_WINDOWS_COMPAT:STRING=(win7|xp)$'
$UseFramework = [bool]($Settings -match '^AW_FRAMEWORK_DLL:BOOL=(ON|TRUE|YES|Y|1)$')
$ExternalAot = [bool]($Settings -match '^AW_EXTERNAL_AOT:BOOL=(ON|TRUE|YES|Y|1)$')
if ($ExternalAot -and !$UseFramework) {
    throw "AW_EXTERNAL_AOT requires AW_FRAMEWORK_DLL=ON."
}
if ($Settings -match '^DREAM_RENDERER:BOOL=(OFF|FALSE|NO|N|0|IGNORE|NOTFOUND|.*-NOTFOUND|)$') {
    throw "Cannot package a headless build. Rebuild $Target with DREAM_RENDERER=ON."
}
$ExeSrc = Join-Path $GameDir "$Target.exe"
if (!(Test-Path -LiteralPath $ExeSrc -PathType Leaf)) {
    $ExeSrc = Join-Path $GameDir "Release\$Target.exe"
}
if (!(Test-Path -LiteralPath $ExeSrc -PathType Leaf)) {
    throw "Cannot find $Target.exe in $GameDir or its Release directory. Build $Target first."
}
$BinDir = Split-Path -Parent $ExeSrc
$SdlSrc = Join-Path $BinDir 'SDL3.dll'
if (!(Test-Path -LiteralPath $SdlSrc -PathType Leaf)) {
    throw "Build the windowed target with shared SDL3 or place its matching SDL3.dll next to $ExeSrc."
}
$Arch = Get-ReleaseArchitecture $ExeSrc
if ((Get-ReleaseArchitecture $SdlSrc) -ne $Arch) { throw "SDL3.dll does not match $Arch" }
if (!$PSBoundParameters.ContainsKey('OutDir')) {
    $OutDir = Join-Path 'dist' $Game.executable
    if ($Arch -eq 'x86') { $OutDir += '-x86' }
}
$Dest = [IO.Path]::GetFullPath([IO.Path]::Combine($RepoRoot, $OutDir))

# Check the exact build set before touching the destination. Only copy the
# named runtime files, even if the build directory contains older artifacts.
$BootStamp = Join-Path $BinDir 'boot.sha256'
$BootHash = $null
if (Test-Path -LiteralPath $BootStamp -PathType Leaf) {
    $Mode = if ($ExternalAot) {
        'framework-external'
    } elseif ($UseFramework) {
        'framework-embedded'
    } else {
        'static'
    }
    $Lines = @(Get-Content -LiteralPath $BootStamp -Encoding ASCII)
    if ($Lines.Count -ne 1 -or $Lines[0] -cnotmatch ('^([0-9a-f]{64})  ' + $Mode + '$')) {
        throw "Expected a $Mode launcher in $BootStamp. Rebuild $Target after changing modes."
    }
    $BootHash = $Matches[1]
    Assert-ReleaseHash $ExeSrc $BootHash
} elseif ($UseFramework) {
    throw "Missing boot.sha256 beside $ExeSrc. Rebuild $Target before packaging."
}

$FrameworkSrc = Join-Path $BinDir 'framework.dll'
$FrameworkStamp = Join-Path $BinDir 'framework.sha256'
$FrameworkHash = $null
if (!$Settings -and !$BootHash -and (Test-Path -LiteralPath $FrameworkSrc)) {
    throw "Missing build configuration in $cache"
}
if ($UseFramework) {
    if (!(Test-Path -LiteralPath $FrameworkStamp -PathType Leaf)) {
        throw "Missing framework.sha256 beside $ExeSrc. Rebuild $Target before packaging."
    }
    $Lines = @(Get-Content -LiteralPath $FrameworkStamp -Encoding ASCII)
    if ($Lines.Count -ne 1 -or $Lines[0] -cnotmatch '^([A-Fa-f0-9]{64})  framework\.dll$') {
        throw "Expected a single SHA-256 entry for framework.dll in $FrameworkStamp"
    }
    $FrameworkHash = $Matches[1]
    Assert-ReleaseHash $FrameworkSrc $FrameworkHash
    if ((Get-ReleaseArchitecture $FrameworkSrc -RequireDll) -ne $Arch) {
        throw "framework.dll does not match $Arch"
    }
}
if ($ExternalAot) {
    # The launcher checks the game ID at runtime. Builds of the core are
    # independently replaceable, so its digest never enters the DLL stamp.
    $CoreSrc = Join-Path $BinDir 'data/core.aot'
    if (!(Test-Path -LiteralPath $CoreSrc -PathType Leaf)) { throw "Missing $CoreSrc" }
    if ((Get-ReleaseArchitecture $CoreSrc -RequireDll) -ne $Arch) {
        throw "core.aot does not match $Arch"
    }
}

# A previous release may already contain a player's dumps, config and save files.
if ((Test-Path -LiteralPath $Dest) -and
    (!(Test-Path -LiteralPath $Dest -PathType Container) -or
     (Get-ChildItem -LiteralPath $Dest -Force | Select-Object -First 1))) {
    throw "Output directory is not empty: $Dest. Use a fresh -OutDir to protect existing files."
}
if ($UseFramework) {
    # A boot stamp and a DLL stamp can each be valid for different builds.
    # Test the selected files together before touching the output directory.
    $Python = 'python'
    foreach ($Line in $Settings) {
        if ($Line -match '^_?Python3_EXECUTABLE:\w+=(.+)$' -and
            (Test-Path -LiteralPath $Matches[1] -PathType Leaf)) {
            $Python = $Matches[1]
            break
        }
    }
    $AotMode = if ($ExternalAot) { 'external' } else { 'embedded' }
    & $Python -B (Join-Path $PSScriptRoot 'tests/check_package_boot.py') $ExeSrc $ExeName $Game.id $Arch $AotMode
    if ($LASTEXITCODE -ne 0) { throw "Cannot verify $Target with framework.dll. Rebuild the matching package." }
}
[IO.Directory]::CreateDirectory((Join-Path $Dest 'data')) | Out-Null

$ExeDest = Join-Path $Dest $ExeName
Copy-Item -LiteralPath $ExeSrc -Destination $ExeDest
if ($BootHash) { Assert-ReleaseHash $ExeDest $BootHash }
Copy-Item -LiteralPath $SdlSrc -Destination (Join-Path $Dest 'SDL3.dll')
if ($UseFramework) {
    $FrameworkDest = Join-Path $Dest 'framework.dll'
    Copy-Item -LiteralPath $FrameworkSrc -Destination $FrameworkDest
    Assert-ReleaseHash $FrameworkDest $FrameworkHash
}
if ($ExternalAot) {
    Copy-Item -LiteralPath $CoreSrc -Destination (Join-Path $Dest 'data/core.aot')
}
$Licenses = Join-Path $Dest 'licenses'
foreach ($Name in @('LICENSE', 'THIRD_PARTY_NOTICES.md', 'notices\THIRD_PARTY_LICENSES.txt', 'notices\LGPL-2.1.txt')) {
    $TargetPath = Join-Path $Licenses $Name
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($TargetPath))
    Copy-Item -LiteralPath (Join-Path $RepoRoot $Name) -Destination $TargetPath
}

$Heading = "$($Game.title) (Atomiswave)"
$Readme = @"
$Heading
$('=' * $Heading.Length)

How to Run
1. Place a copy of your own lawful cartridge dump in the "data" folder
   next to $ExeName. Use individual chip files or a ZIP or 7Z archive.
2. Launch $ExeName.
   - If your verified dump is beside $ExeName, the launcher moves it into
     "data" when possible. It keeps archives and leaves existing files intact.
   - If the files are missing, place your dump in "data" and click Confirm.

Files next to $ExeName
- config.toml stores your settings and input bindings.
- nvram/ stores BIOS flash and TEST settings.
- states/ stores quick saves.
- logs/ stores diagnostics, including miss_func.tsv for untranslated functions.
When updating an older installation, keep your old data/ folder. The launcher
recognizes earlier settings and saves there.

Press Tab to open settings. Under More Settings, open Arcade Settings to
edit the game, system or Free Play options. F7 saves the current slot and
F8 loads it. Keep different architectures and compiler families in separate
folders. Quick saves are specific to compatible builds.
In Input Settings, open Game Input and choose an Input Device for each player.
Both players can share the keyboard. Each controller belongs to one player.
Use Guide or press both sticks together to open the menu on a standard gamepad.

Window shortcuts
- F11 or Alt+Enter toggles borderless fullscreen.
- Ctrl+F11 saves a diagnostic frame capture.

Default Controls
- Menu: Tab (Language can be switched between English / 简体中文 / 繁體中文)
- Pause: ~
- Show FPS: F10
- Screenshot: F12
- Coin: 5 (1P) / 6 (2P)
- Start: 1 (1P) / 2 (2P)
- 1P Movement / Buttons 1-6: WASD / J K L U I O

This build uses Atomiswave Recomp, based on dream-recomp.
https://github.com/phobos665/dream-recomp
See licenses/LICENSE and licenses/THIRD_PARTY_NOTICES.md.
"@
if ($ExternalAot) {
    $Readme += @"


Updating the game program
The game runs native code from data/core.aot. Use only trusted updates for
game ID $($Game.id) and architecture $Arch. Close the game, back up core.aot
and replace only data/core.aot. Keep your cartridge dump, settings and saves.
Start the game again to use the update. A matching game ID does not guarantee
compatibility. If the update fails, restore your previous core.aot.
"@
} elseif ($UseFramework) {
    $Readme += @"


Updates
The compressed game program is embedded in framework.dll. Close the game
before installing an update. Keep $ExeName, framework.dll and SDL3.dll
from the same $Arch release. Preserve your cartridge dump, settings and saves.
"@
}
if ($Settings -match '^DREAM_NETPLAY:BOOL=ON$') {
    $Readme += @"


P2P Play
Press Tab and choose P2P Play. Both players need the same simulation core.
The host creates a room and shares the displayed UDP port (default 10086).
The guest enters the host's IPv4 address and port. Both players select Ready.
Use a trusted peer. Each player needs their own matching game data.
Matches use a temporary board and leave personal NVRAM files untouched.
"@
}
Set-Content -LiteralPath (Join-Path $Dest "README.txt") -Value $Readme -Encoding UTF8

$ImGuiLic = Join-Path $RepoRoot "third_party\imgui\LICENSE.txt"
Copy-Item -LiteralPath (Join-Path $RepoRoot "third_party\SDL_GameControllerDB\LICENSE") `
    -Destination (Join-Path $Licenses "LICENSE-SDL_GameControllerDB.txt")
if (Test-Path -LiteralPath $ImGuiLic -PathType Leaf) {
    Copy-Item -LiteralPath $ImGuiLic -Destination (Join-Path $Licenses "LICENSE-imgui.txt")
}
if ($compat) {
    Copy-Item -LiteralPath (Join-Path $RepoRoot "third_party\YY-Thunks-LICENSE.txt") `
        -Destination (Join-Path $Licenses "LICENSE-YY-Thunks.txt")
}

Write-Host "Release package ready at: $Dest"
Get-ChildItem -LiteralPath $Dest | Select-Object Name, Length
