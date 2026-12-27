# Metal Slug 6 PC Port (Atomiswave Static Recompilation)

This PC port of **Metal Slug 6** (Atomiswave `ax3001`) is based on **[dream-recomp](https://github.com/phobos665/dream-recomp)**.

You can play the game from start to finish. The port remains under active development.

> **AI-Assisted Development Notice:** This project was developed with extensive use of AI.
>
> **Legal Notice:** This repository contains **no copyrighted game assets, ROMs, BIOS images, or decrypted game binaries**. You must supply a lawful dump of your own Atomiswave cartridge.

## Features

- **Static recompilation** of the game's SH-4 code to C++20 at build time, with Atomiswave hardware emulation and PVR rendering.
- **MAME-style menu (`Tab`)** gives direct access to input, video, and sound settings. During offline play, **More Settings** contains [Arcade Settings](docs/atomiswave.md#arcade-settings), Patches, Cheats, and Interface Language (English, Simplified Chinese, or Traditional Chinese).
- **Sound settings** in the Tab menu adjust master volume, background music, sound effects and voices during play. The voice control covers announcements and character vocals, including rescued prisoners. Each control defaults to 100%. Use Left and Right to adjust in 5% steps or Delete to reset the selected control.
- **Video settings** include optional 448p overscan cropping and two filters on every renderer, Original and Linear Softening. **Stretch to Window** fills the window or fullscreen display and allows free resizing. It defaults to off to preserve the aspect ratio. Vulkan and Direct3D 11 also support ScaleNxPlus and xBrz. ScaleNxPlus scales sprites on the GPU at 2× for 1× internal rendering and at 4× for higher integer internal resolutions. The finished frame is scaled linearly to the window. xBrz automatically selects a GPU sprite scaling factor from 2× to 6× based on the viewport and internal resolution. [Sprite filter details](docs/runtime-render.md#metal-slug-6-sprite-filters)
- **[Input Settings](docs/atomiswave.md#inputs)** supports a shared keyboard and separate controllers. You can reconnect a controller during play without losing its bindings.
- **Window shortcuts** include fullscreen (`F11` or `Alt+Enter`), pause (`~`), the frame-rate and speed counter (`F10`), screenshots (`F12`) and diagnostic frame captures (`Ctrl+F11`).
- **[Save states](docs/save-state.md)** provide nine slots. Select one under `Tab → Save States`. Press `F7` to overwrite the current slot or `F8` to load it. The selection survives a restart. Keep x86 and x64 saves separate.
- **[P2P play](docs/netplay.md)** is enabled by default in both Windows packages. Players using x86 and x64 can join the same room. Open `Tab → P2P Play` to host or join a match. Each player can use a different renderer.
- **`config.toml`** stores interface language, video and sound settings, input bindings, and patch preferences. The menu can import legacy `patches.toml` and `bindings.txt` from the same directory when `config.toml` is missing.
- **Runtime patches**
  - **Force Maximum Brightness** (`maximum_brightness`) applies the game's maximum-brightness setting, including startup logos, the opening animation, and the Rush gauge.
  - **Remove Black Borders** (`remove_overscan_bars`) removes the top and bottom masks and extends the backgrounds on the character select, ending, GAME OVER and ranking screens. It disables 448p cropping while active.
  - **Stage 2 Boss Sky Fix** (`stage_2_boss_sky`) matches the backdrop to the sky tiles on the boss slope and repairs visible tile seams.
  - **Debug Menu** (`debug_menu`) unlocks the game's built-in debug menu.
  - **Render Timing Optimization** (`render_timing`) lets late battle frames start drawing as soon as the back buffer is free. Display swaps remain synchronized to VBlank.
  - **Loading Optimization** (`loading_optimization`) speeds up cartridge transfers and reduces idle-thread overhead while preserving the boot warning countdown.
  - **Map Resource Preload** (`map_resource_preload`) prepares the map animation archive index in advance and reuses it at scripted transitions, including 1-1-2, 3-03 and 3-04.
- **Cartridge loading** accepts a complete set of loose chips, a ZIP or a 7Z archive. [Running the Windows package](#running-the-windows-package)

## Running the Windows Package

1. Extract the complete package into a writable folder. Keep its executable, DLLs and any included `data/core.aot` together.
2. Put your own lawful cartridge dump in `data/` as loose chips or a single unencrypted ZIP or 7Z. Keep the original chip names. The archive name can vary.
3. Start `MetalSlug6.exe`. It verifies the chips and reads archives directly in memory. No compiler is needed.

If you put a complete dump beside the executable, the launcher moves it into `data/` after verification when possible. It keeps archives intact and leaves conflicting files alone. See [package layouts and archive limits](docs/framework-aot.md#player-files).

In the combined Windows build, open **Tab → Video Settings**, select a renderer, then choose
**Apply renderer and restart game**.

**Automatic** on x64 tries Direct3D 11, Vulkan, Direct3D 9Ex, then OpenGL 3.3.
The x86 compatibility build tries Direct3D 11, Direct3D 9Ex, traditional Direct3D 9, then
OpenGL 3.3. Use `--dx9classic` to try traditional Direct3D 9 first on x86. A manual choice goes first.
If it fails to initialize, the launcher tries the remaining backends once each in the same order.
The menu shows the active renderer and keeps your saved preference. For a single launch you can
also pass `--dx11`, `--vulkan`, `--dx9`, or `--opengl`.

## Repository Layout

```text
framework/
├── aw/              Atomiswave board, flash, cartridge bus and arcade controls
├── rom/             Cartridge discovery, archive reading and verification
├── runtime/         SH-4 execution, AICA, PVR, memory and other devices
├── native/          Shared native routines registered by the game adapter
├── netplay/         Optional UDP sessions, input prediction and rollback
├── audio/           SDL3 audio output
├── input/           SDL device discovery, hotplug, action mapping and binding capture
├── render/          Shared SDL window, graphics devices, presentation and UI
├── boot/            Profile checks, board setup, guest execution and video queue
└── patches/         Shared patch interface and lifecycle
game/                Metal Slug 6 profile, hooks, patches, settings and translations
translator/          SH-4 to C++ translator
cmake/               Shared build rules, including aw_add_game()
tools/               Cartridge preparation, translation and packaging
tests/               SH-4 translation tests
third_party/         Vendored dependencies and notices
docs/                Architecture and build guides
local/               Your dump, generated payload and settings (ignored by Git)
```

## Building from Source

Use CMake 3.24 or newer, Python 3.11 or newer and a C++20 toolchain. Windowed builds need
SDL3. Builds that include Vulkan also need Vulkan development files and `glslc`.
Run the commands from the repository root.

<details>
<summary>Upgrading from the old <code>src/</code> layout</summary>

Close the game and back up your files. For the same cartridge revision, copy the following files.

| Old location | New location |
| --- | --- |
| `src/game/cart/` | `local/rom/` |
| `src/game/config.toml` | `local/config.toml` |
| `src/game/nvram/` or `src/game/save/` | `local/nvram/` |

Keep any newer files at the destination. Run the preparation steps below again and use a fresh build directory.

</details>

### Prepare the ROM data

Place your own lawful cartridge dump in `local/rom/` as individual chip files or a single ZIP archive.
Keep the original chip filenames inside the ZIP. For a 7Z, extract the chips to
`local/rom/` first. The Python build tools accept loose chips and ZIP only.

```sh
python -m pip install numpy
python tools/prepare.py
```

You can also pass `--roms` with a directory or ZIP path. The tool checks the chips and
boot header, keeps your input files, and writes the program to
`local/extracted/mslug6_payload.bin`. Run it **before configuring CMake**. If you configured
without a payload, run the configure command again to add the `mslug6_boot` target.

### Linux

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DDREAM_RENDERER=ON -DDREAM_EXTRA_FILTERS=ON
cmake --build build --target mslug6_boot --parallel
./build/game/mslug6_boot --config game/game.toml --window
```

### Windows

Choose a separate build directory for each compiler, architecture and package format.

- **MSVC** links the game into a static EXE. The example below targets Windows 7 SP1 x64. See [Windows compatibility builds](docs/build-windows-compat.md) for Windows XP SP3 x86 with SSE2 and the required SDL3 build.
- **MinGW with Ninja** defaults to a game-specific `framework.dll` containing compressed, ahead-of-time compiled code. Both x86 with SSE2 and x64 target Windows 7 SP1 or later. See [DLL builds](docs/framework-aot.md#build-a-dll-package) for embedded and replaceable cores.

Use an x64 Developer PowerShell for Visual Studio with Ninja, the Vulkan SDK, and Windows SDK
`fxc`. Set the `SDL3_ROOT` environment variable to the SDL3 development package directory for
Visual C++. The `DREAM_VULKAN_DX11` option builds all four renderers. The launcher loads graphics libraries on demand. A compatible Direct3D or OpenGL
driver can run the game without a Vulkan loader.

New switchable Windows builds enable sprite filters and P2P play by default.
The examples also set both options explicitly for existing CMake caches.
Use `-DDREAM_NETPLAY=OFF` for offline builds. Both peers need a compatible
[netplay core](docs/netplay.md#compatibility-checks).

```powershell
cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release -DDREAM_RENDERER=ON `
  -DDREAM_VULKAN_DX11=ON -DDREAM_WINDOWS_COMPAT=win7 -DDREAM_WERROR=OFF `
  -DDREAM_NETPLAY=ON -DDREAM_EXTRA_FILTERS=ON -DAW_FRAMEWORK_DLL=OFF `
  -DDREAM_WIN32_GUI=ON "-DSDL3_DIR=$env:SDL3_ROOT/cmake"
cmake --build build-win --target mslug6_boot --parallel
.\build-win\game\mslug6_boot.exe --config game/game.toml --window
```

### Package the Windows build

After building `mslug6_boot`, run the packager. It reads the game name and executable
from the generated `build-win/game/profile/project.json`. The default output is
`dist/MetalSlug6/` for x64 or `dist/MetalSlug6-x86/` for x86. The destination must be
empty or absent. To keep multiple builds, choose a fresh `-OutDir` for each one.

```powershell
pwsh -File tools/package_release.ps1 -BuildDir build-win -OutDir dist/MetalSlug6-release
```

The packager includes the matching runtime files and licenses. For AOT builds
it runs the [launcher checks](docs/framework-aot.md#inspect-a-package-before-launch)
before copying files. Package only trusted builds on Windows.
Supply the cartridge separately as described in [Package setup](#running-the-windows-package).

| Launch mode | Cartridge files | Menu settings | Board settings | Quick saves |
| --- | --- | --- | --- | --- |
| Source build with `--config game/game.toml` | `local/rom/` | `local/config.toml` | `local/nvram/` | `local/states/` |
| Portable launch without `--config` | `data/` | `config.toml` | `nvram/` | `states/` |

Portable paths are relative to the executable. Keep legacy `data/` folders when
upgrading. [Quick saves](docs/save-state.md) depend on the compiler and architecture.
Wait for disk confirmation before copying a slot.

Each launch writes a separate [runtime log](docs/logging.md) under `logs/` beside
the executable. Windows crash dumps are disabled by default.

For a development build, see [finding untranslated SH-4 functions](docs/discovery.md).
It describes the optional interpreter fallback and the automatic discovery logs.

## License & Third-Party Notices

Licensed under **GPL-2.0** (see [LICENSE](LICENSE)). See [docs/THIRD-PARTY.md](docs/THIRD-PARTY.md) for all vendored libraries and hardware documentation attributions.

## Acknowledgements

- **[dream-recomp](https://github.com/phobos665/dream-recomp) (phobos665)** — The upstream project that provides the SH-4 static recompiler and Dreamcast runtime.
- **[MAME](https://github.com/mamedev/mame)** — The reference for the Atomiswave cartridge board, ROM decryption, G1 DMA, and flash behavior. [Source and license notices](docs/THIRD-PARTY.md#mame-bsd-3-clause)
- **[Flycast](https://github.com/flyinghead/flycast)** — A Dreamcast and Atomiswave emulator that provided code and references for dream-recomp's AICA, ARM7, and PVR implementations.
- **[DEmul](https://www.emulation64.com/files/info/835/k/)** — A Dreamcast and Atomiswave emulator used as a reference for comparing Metal Slug 6 audio playback.
- **[nullDC](https://github.com/skmp/nullDC-v1)** — An early Dreamcast emulator used as a reference for AICA audio emulation.
- **[SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB)** — Community controller mappings that supplement SDL on Windows. [zlib license](third_party/SDL_GameControllerDB/LICENSE)
- **[kofxi-port](https://github.com/LetramChi/kofxi-port) (LetramChi)** — An independent Atomiswave static recompilation port of The King of Fighters XI.
- **Andrea Mazzoleni** for the Scale2x rules and **Hawkynt** for the ScaleNxPlus reference implementation. [Scale2x](https://www.scale2x.it/algorithm) · [ScaleNxPlus](https://github.com/Hawkynt/C--FrameworkExtensions/blob/89c3f77fb80bef1b0b5c37e44e638816a03d6541/System.Drawing.Extensions/ColorProcessing/Resizing/Rescalers/ScaleNxPlus.cs)
- **The DeSmuME team and Hyllian** for the xBRZ texture shaders adapted from PPSSPP, and **Zenju** for the xBRZ algorithm and corner coverage weights. [Shader and scaler attribution](docs/THIRD-PARTY.md#vendored-dependencies)
- **GSC2007** — The Rev. 3 input rules inspired the optional [GSC2007 Rev.4](framework/boot/boot_socd.h) mode, which also incorporates diagonal transitions from FBA Shuffle. Metal Slug 6 uses immediate last-input priority by default.
