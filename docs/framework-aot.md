# Prebuilt Windows packages

The developer translates and compiles the game ahead of time (AOT). A
player needs the matching release and a lawful [cartridge dump](../README.md#running-the-windows-package).
The program starts offline without a compiler, translator or build system.

On Windows x86 and x64, MinGW GCC or Clang with single-configuration Ninja
defaults to **embedded AOT**. MSVC and other toolchains without DLL support
default to a static EXE. `AW_EXTERNAL_AOT` defaults to `OFF` everywhere.

| Release format | `AW_FRAMEWORK_DLL` | `AW_EXTERNAL_AOT` | Where translated code lives |
| --- | --- | --- | --- |
| DLL with embedded AOT | `ON` | `OFF` | Zstd-compressed resource in `framework.dll` |
| DLL with external AOT | `ON` | `ON` | Replaceable module in `data/core.aot` |
| Static EXE | `OFF` | `OFF` | Linked into the game executable |

Both DLL formats target Windows 7 SP1 or later. To select a static EXE with
MinGW and keep the Windows 7 platform settings for switchable renderers
and netplay, pass `-DAW_FRAMEWORK_DLL=OFF -DAW_MINGW_WIN7=ON`.
For MSVC, see the [Windows build guide](build-windows-compat.md).
Use fresh build directories because CMake retains previous selections.

## What ships

The default MinGW package has this layout.

```text
MetalSlug6/
  MetalSlug6.exe
  framework.dll
  SDL3.dll
  README.txt
  licenses/
  data/
```

Static builds omit `framework.dll`. External AOT builds add `data/core.aot`.
Use a complete new package to change formats. Adding a core file to an
embedded build has no effect.

Both DLL builds keep the game adapter, patches, native helpers, hardware
runtime, renderer, audio and input in `framework.dll`. The launcher and DLL
are specific to the game. With embedded AOT, updating the translated program
requires replacing the DLL. With external AOT, developers can
[ship a translation fix separately](#build-a-translation-fix).

## Replace an external core

**Only install cores from a trusted source.** Despite its extension,
`data/core.aot` is a Windows dynamic library that runs native code.
Offline play checks the replacement core's game ID. The loader does not
require matching build versions, program CRCs or a specific core digest.
You are responsible for compatibility.
Windows must still be able to load the module and its dependencies, and
the core must contain intact program data.

1. Close the game. Back up `data/core.aot` outside the game directory.
2. Obtain a core for the same game and architecture (x86 or x64). Replace
   only `data/core.aot`. Keep your cartridge dump and other files in place.
3. Restart the game and repeat the affected sequence. If the update fails,
   close the game and restore the backup.

The normal cartridge and [netplay checks](netplay.md#compatibility-checks)
still apply. For online play the core must export `aw_core_execution_version` and
report the same SH-4 math and timing revisions as its host. An older core without that
export can still run offline. Use the same translation update on both peers, each built
for its own architecture. Passing the handshake alone does not establish
that two different translations behave identically.

## Player files

Keep a backup of your dump. Place a complete chip set, one ZIP or one 7Z
in `data/`. Use the chip names in the game's cartridge manifest. The
launcher checks the names, sizes and CRC32 values and keeps archives intact.
It searches in this order.

1. Loose chips, then ZIP, then 7Z in `data/`.
2. Loose chips in the previous `data/cart/` directory.
3. Loose chips, then ZIP, then 7Z beside the executable.

A verified set or archive beside the executable moves into `data/` when
possible. If a move fails, the launcher can still use the verified dump.
It never overwrites a conflicting file. Keep each set together in a single
directory or archive.

Use unencrypted ZIP (stored or Deflate) or single-volume 7Z (including
LZMA and LZMA2). Each archive may have up to 4,096 entries. The 7Z reader
limits the blocks it needs to decompress to 256 MiB total, including other
files sharing a solid block. If that limit is exceeded, supply the chips
alone. The runtime reads archives in memory. The Python development tools
accept a chip directory or ZIP.

| Path beside the executable | Purpose |
| --- | --- |
| `config.toml` | Settings and input bindings |
| `nvram/` | Board flash, SRAM and TEST settings |
| `states/` | [Quick saves](save-state.md) |
| `logs/` | [Diagnostics](logging.md) and [untranslated functions](discovery.md) in `miss_func.tsv` |

Test updates in a fresh directory first. Close the game before replacing
the program files. Keep your dump and player files, including settings
and saves in an older `data/` layout. Save compatibility depends on the
game, compiler and pointer width. Keep a copy of the previous release
and its slots when switching architectures or toolchains.

## Build a DLL package

[Prepare the game program](../README.md#prepare-the-rom-data) first.
Use a separate build directory for each architecture, compiler and release
format. Run these commands in PowerShell at the repository root. Install
CMake 3.24+, Ninja, Python 3.11+ with NumPy, the Windows SDK with `fxc.exe`
and the target's MinGW toolchain. Put the compiler tools on `PATH`.

| Target | Example toolchain | Switchable backends |
| --- | --- | --- |
| x86 with SSE2 | WinLibs GCC i686 | Direct3D 11, Direct3D 9Ex, Direct3D 9 and OpenGL 3.3 |
| x64 | LLVM-MinGW x86-64 | Direct3D 11, Vulkan, Direct3D 9Ex and OpenGL 3.3 |

Set `SDL3_DIR` to the shared SDL3 SDK's CMake directory **for the target**.
Set `ZSTD_DLL` to the path of a libzstd encoder DLL **for the Python
interpreter running the build**. A 64-bit Python needs a 64-bit encoder
even when producing an x86 package. The game links its decoder statically.

Leave `$external` at `OFF` for embedded AOT. Set it to `ON` for a replaceable core.

```powershell
$external = 'OFF'
```

For x86 use the following compiler and window options.

```powershell
$build = "build-dll-x86-external-$external"
$compiler = @('-DCMAKE_C_COMPILER=gcc', '-DCMAKE_CXX_COMPILER=g++', '-DCMAKE_RC_COMPILER=windres')
$window = '-DDREAM_WINDOWS_DX_GL=ON'
```

For x64, install the Vulkan SDK including `glslc` and use these options.

```powershell
$build = "build-dll-x64-external-$external"
$compiler = @('-DCMAKE_C_COMPILER=clang', '-DCMAKE_CXX_COMPILER=clang++', '-DCMAKE_RC_COMPILER=windres')
$window = '-DDREAM_VULKAN_DX11=ON'
```

Run the remaining steps with `SDL3_DIR` set for the selected architecture.

```powershell
$flags = @('-DCMAKE_BUILD_TYPE=Release', '-DDREAM_BUILD_TESTS=OFF', '-DDREAM_WERROR=OFF',
           '-DAW_FRAMEWORK_DLL=ON', "-DAW_EXTERNAL_AOT=$external", '-DDREAM_EXTRA_FILTERS=ON',
           '-DDREAM_NETPLAY=ON', '-DDREAM_RENDERER=ON', '-DDREAM_WIN32_GUI=ON',
           "-DSDL3_DIR=$env:SDL3_DIR", "-DAW_AOT_ZSTD_LIBRARY=$env:ZSTD_DLL")
cmake -S . -B $build -G Ninja @compiler @flags $window
cmake --build $build --target mslug6_boot mslug6_lan --parallel 4
& ".\$build\game\mslug6_lan.exe" --aot-probe
python -B tools/tests/check_framework_start.py "$build/game/mslug6_boot.exe"
python -B tools/tests/check_framework_start.py "$build/game/mslug6_lan.exe"
pwsh -File tools/package_release.ps1 -BuildDir $build
```

- **Direct3D 11 only.** Set `$window` to `'-DDREAM_DX11=ON'` on either architecture.
- **Offline only.** Set `DREAM_NETPLAY=OFF`. Build and check only `mslug6_boot`. Omit the `mslug6_lan` commands.
- **Headless tests.** Set `DREAM_RENDERER=OFF` and `DREAM_WIN32_GUI=OFF`, omit the window option and skip desktop packaging. Build `mslug6_lan` with netplay or `mslug6_boot` without it.
- **Interpreter fallback.** Set `DREAM_RUNTIME_INTERPRETER=ON` to interpret missing SH-4 calls and resumptions. It defaults to off. `DREAM_DEV_INTERPRETER` enables it as well. Use matching execution modes on both ends of a network session.

The [build module](../cmake/AwAot.cmake) invokes the [object packer](../tools/aot/pack.py)
to compress each translated unit as a Zstd level 9 frame. The module that
owns these frames also carries their integrity metadata, bindings, function
registration and resume tables. **Do not distribute the intermediate
`game/aot/core.aot`.** The finished external module is `game/data/core.aot`
under the build directory.

The [packager](../tools/package_release.ps1) checks the desktop launcher's
`boot.sha256` and the DLL's `framework.sha256` before copying the release
files. It writes to a fresh directory under `dist/` and appends `-x86` to
32-bit output. Use `-OutDir` to choose an empty destination. The release
excludes the build stamps, cartridge dumps and user files.

## Build a translation fix

Start from the external build for the affected release. Review the player's
[`logs/miss_func.tsv`](discovery.md#player-diagnostic-file) and reproduce
the miss. The log is diagnostic input. The player never runs a compiler.
Confirm each call target against the prepared program. Treat resume misses
as continuations and check the enclosing translation before adding entries.

Use a [reviewed candidate file](discovery.md#review-a-developer-fallback-report-and-rebuild)
to add missing calls without editing the source profile. Keep the original
EXE, DLL and core in a separate test package. In the same PowerShell environment
as the initial build, set `$build` to that architecture's external build tree.
The example uses the x64 package. For x86 use `dist/MetalSlug6-x86/`.

```powershell
$candidates = (Resolve-Path 'local/candidates.toml').Path
cmake -S . -B $build "-DAW_TRANSLATION_CANDIDATES:FILEPATH=$candidates"
cmake --build $build --target aw_external_core --parallel 4
python -B tools/tests/check_framework_start.py "dist/MetalSlug6/MetalSlug6.exe" --replacement "$build/game/data/core.aot"
```

The check tries both cores on temporary copies and verifies that the EXE
and DLL stay unchanged. Then copy only `$build/game/data/core.aot` into the
test package's `data/` directory and repeat the failing sequence without
interpreter fallback. Repeat for each supported CPU architecture. Clear
`AW_TRANSLATION_CANDIDATES` when returning to the original plan.

A core-only update works when the original DLL already supplies every
interface the translation needs. Ship a complete package for changes
to the runtime, adapter, game patches or native helper implementations.

## Inspect a package before launch

The [Windows launcher](../framework/boot/prebuilt/launcher.cpp) resolves the
application directory, starts [logging](logging.md) and installs the
configured exception handler before loading the adjacent DLL. It checks the
interface version, game ID, architecture, program mode and requested driver.
A missing DLL or damaged core can therefore leave a startup diagnostic.

The [host code](../framework/host/) handles process options, portable paths
and log forwarding in C++. The Windows entry point handles module loading
and error dialogs. The DLL receives borrowed UTF-16 paths and callbacks
through `aw_framework_run_v2` for one synchronous invocation. Each module
owns its C++ objects. Game arguments, cartridge loading and settings import
stay in the driver. Older launchers can still call `aw_framework_run_v1`.
New launchers require the v2 run entry. Distribute the matching pair.

Package trusted AOT builds on a Windows machine that can run the target
architecture. The script uses the Python interpreter configured by CMake
or `python` on `PATH`. In a temporary directory, it checks the package
identity with `--framework-info`, loads the core with `--aot-probe` and
verifies the boot driver with `--help`. This catches mismatched startup
interfaces even when both files have valid fingerprints. These checks run
before the output directory is created and require no cartridge or saves.

Static builds, including the Linux offline build, keep their direct entry
point. The Windows AOT formats use PE modules. Use a console build to run
the following standalone diagnostics.

```powershell
& ".\$build\game\mslug6_lan.exe" --version
& ".\$build\game\mslug6_lan.exe" --help
& ".\$build\game\mslug6_lan.exe" --framework-info
& ".\$build\game\mslug6_lan.exe" --aot-probe
```

`--framework-info` reads the [DLL metadata](../framework/boot/prebuilt/entry.h)
without decompressing the program. Check the game ID, architecture and
prepared program's CRC32. In `mode=embedded` the digest identifies the
embedded resource. In `mode=external` the DLL reports a zero digest and
can be inspected without the core. Static executables omit these diagnostics.

`--aot-probe` runs the [loader](../framework/boot/core_loader.cpp) and
exits before gameplay. The loader verifies the embedded resource's size
and digest, decompresses each unit in memory and resolves its references.
It writes no temporary program files. If validation fails, restore the
external core or embedded DLL from a trusted release. Set `AW_AOT_TIMING=1` in the environment
to print loader timings to standard error during a normal launch.

Each of these commands runs without creating logs, importing settings or
initializing a cartridge. `--version` reports the game ID, framework project
version and launcher architecture even when the DLL is missing. `--help`
uses the selected driver's option descriptions without preparing the core.

The [startup check](../tools/tests/check_framework_start.py) uses temporary
copies to exercise missing or damaged files. Pass `--other-architecture DIR`
to check a build of the same game for the other architecture, or
`--other-game DIR` for a different game on the same architecture.
Run on the target Windows version and graphics hardware as well. Import
checks and runs under WOW64 alone cannot establish native Windows 7 x86
compatibility.
