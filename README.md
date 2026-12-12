# Metal Slug 6 PC Port (Atomiswave Static Recompilation)

A PC static recompilation port of **Metal Slug 6** (Atomiswave `ax3001`), built on **dream-recomp**, a Sega Dreamcast static recompilation framework. The port adds Atomiswave cartridge support and a choice of Direct3D, Vulkan and OpenGL renderers. It uses SDL3 for audio and input and Dear ImGui for a MAME-style menu.

The port already supports a full playthrough, and development is ongoing.

> **AI-Assisted Development Notice:** This project was developed with extensive use of AI.
>
> **Legal Notice:** This repository contains **no copyrighted game assets, ROMs, BIOS images, or decrypted game binaries**. You must supply a lawful dump of your own Atomiswave cartridge.

## Features

- **Static recompilation** of the game's SH-4 code to C++20 at build time, with Atomiswave hardware emulation and PVR rendering.
- **MAME-style settings menu (`Tab`)** for input, video, arcade settings, and patches, with English, Simplified Chinese, and Traditional Chinese interfaces. [Arcade settings guide](docs/atomiswave.md#arcade-settings)
- **Video settings** include optional 448p overscan cropping and two modes on every renderer, Original and Linear Softening. Vulkan and Direct3D 11 also support ScaleNxPlus and xBrz. ScaleNxPlus scales sprites on the GPU at 2× for 1× internal rendering and at 4× for higher integer internal resolutions. The finished frame is scaled linearly to the window. xBrz automatically selects a GPU sprite scaling factor from 2× to 6× based on the viewport and internal resolution. [Sprite filter details](docs/runtime-render.md#metal-slug-6-sprite-filters)
- **Window shortcuts** include Pause (`~`) and the frame-rate and emulation-speed display (`F10`).
- **`config.toml`** stores interface language, video settings, input bindings, and patch preferences. It automatically imports legacy `patches.toml` and `bindings.txt` when needed.
- **Runtime patches**
  - **Force Maximum Brightness** (`maximum_brightness`) applies the game's maximum-brightness setting, including startup logos, the opening animation, and the Rush gauge.
  - **Stage 2 Boss Sky Fix** (`stage_2_boss_sky`) matches the backdrop to the sky tiles on the boss slope and repairs visible tile seams.
  - **Debug Menu** (`debug_menu`) unlocks the game's built-in debug menu.
  - **Loading Optimization** (`loading_optimization`) speeds up cartridge transfers and reduces idle-thread overhead while preserving the boot warning countdown.
  - **1-1-2 Map Preload** (`fast_section_112`) opens the 1-1-2 map animation archive during 1-1-1 and reuses it at the transition.
- **Automatic cartridge preparation** verifies and prepares your cartridge dump on first launch. [Running the Windows package](#running-the-windows-package)

## Running the Windows Package

1. Extract the Windows package to a folder and find `data/` next to `MetalSlug6.exe`.
2. Copy a `.zip` containing all chip files from your own lawful cartridge dump into `data/`.
   Keep the chip filenames inside the ZIP. You can use any ZIP filename, and the chip files may
   be at the root of the ZIP or inside a folder. You can also place the loose chip files directly
   in `data/`.
3. Start `MetalSlug6.exe`. On first launch, it extracts and verifies the chip files and prepares
   them for play. After successful preparation, it removes the copy of the ZIP from `data/`.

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
mslug6-port/
├── .github/workflows/ci.yml   # Linux (GCC + Vulkan/ImGui), Windows, clang-format CI
├── cmake/                     # Shared compiler/determinism flags
├── docs/                      # Atomiswave notes, core architecture docs, third-party licenses
├── src/
│   ├── audio/                 # SDL3 audio sink
│   ├── aw/                    # Atomiswave ROM board cipher, G1 DMA, flash, arcade controls
│   ├── game/                  # Metal Slug 6 config (mslug6.toml, patches.toml, symbols.tsv)
│   ├── render/                # PVR renderers and MAME-style Dear ImGui overlay
│   ├── runtime/               # SH-4 runtime, AICA, Holly, Maple, boot launcher & patches
│   └── translator/            # SH-4 → C++ static recompiler (dream-translate)
├── tests/                     # SH-4 emitter & unit tests
├── third_party/               # Dear ImGui, doctest, toml++, libchdr (with miniz)
└── tools/                     # Build helpers & Windows release packager
```

## Building from Source

Use CMake 3.24 or newer, Python 3.10 or newer, and a C++20 toolchain. Windowed builds need
SDL3. Builds that include Vulkan also need Vulkan development files and `glslc`.

### Prepare the ROM data

Place the individual chip files from your own lawful cartridge dump in `src/game/cart/`. If your
dump is in a ZIP, extract the chip files into that directory before running the preparation tool.
The tool reports any missing files.

The preparation tool uses NumPy. From the repository root, install NumPy in your Python environment
and generate the local translation payload in `src/game/extracted/` before configuring CMake. CMake
needs the payload to add the `mslug6_boot` target.

```sh
python -m pip install numpy
python tools/prepare_ms6.py --roms src/game/cart
```

### Linux

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DDREAM_RENDERER=ON
cmake --build build --target mslug6_boot --parallel
./build/src/game/mslug6_boot --config src/game/mslug6.toml --window
```

### Windows

The x64 package targets Windows 7 SP1 and later. For the separate x86 SSE2 build targeting
Windows XP SP3, see [Windows compatibility builds](docs/build-windows-compat.md).
Keep the two SDL3 DLLs in separate package folders.

Use an x64 Developer PowerShell for Visual Studio with Ninja, the Vulkan SDK, and Windows SDK
`fxc`. Set `$SDL3Root` to the SDL3 development package for Visual C++. The existing `DREAM_VULKAN_DX11` option now builds all four
renderers. The launcher loads graphics libraries on demand. A compatible Direct3D or OpenGL
driver can run the game without a Vulkan loader.

```powershell
$SDL3Root = 'C:\SDK\SDL3'
cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release -DDREAM_RENDERER=ON `
  -DDREAM_VULKAN_DX11=ON -DDREAM_WINDOWS_COMPAT=win7 -DDREAM_WERROR=OFF `
  -DDREAM_WIN32_GUI=ON "-DSDL3_DIR=$SDL3Root/cmake"
cmake --build build-win --target mslug6_boot --parallel
.\build-win\src\game\mslug6_boot.exe --config src/game/mslug6.toml --window
```

### Package the Windows build

After building `mslug6_boot`, run the packager. It defaults to `dist/MetalSlug6/` for x64 and
`dist/MetalSlug6-x86/` for the XP build. It recreates the
selected output directory. Use a fresh `-OutDir` to preserve an existing package and its `data/`
directory, including NVRAM.

```powershell
pwsh -File tools/package_release.ps1 -BuildDir build-win -OutDir dist/MetalSlug6-release
```

Run the resulting `MetalSlug6.exe` with your cartridge dump in its `data/` folder. [Package setup](#running-the-windows-package)

The packaged game stores its BIOS flash and TEST settings in `data/nvram/`. A source build
stores them in `src/game/nvram/`. The launcher can import images from an existing `save/` directory
next to `nvram/`.

## License & Third-Party Notices

Licensed under **GPL-2.0** (see [LICENSE](LICENSE)). See [docs/THIRD-PARTY.md](docs/THIRD-PARTY.md) for all vendored libraries and hardware documentation attributions.

## Acknowledgements

- **[dream-recomp](https://github.com/phobos665/dream-recomp) (phobos665)** — The upstream project that provides the SH-4 static recompiler and Dreamcast runtime.
- **[MAME](https://github.com/mamedev/mame)** — The reference for the Atomiswave cartridge board, ROM decryption, G1 DMA, and flash behavior. [Source and license notices](docs/THIRD-PARTY.md#mame-bsd-3-clause)
- **[Flycast](https://github.com/flyinghead/flycast)** — A Dreamcast and Atomiswave emulator that provided code and references for dream-recomp's AICA, ARM7, and PVR implementations.
- **[DEmul](https://www.emulation64.com/files/info/835/k/)** — A Dreamcast and Atomiswave emulator used as a reference for comparing Metal Slug 6 audio playback.
- **[nullDC](https://github.com/skmp/nullDC-v1)** — An early Dreamcast emulator used as a reference for AICA audio emulation.
- **[kofxi-port](https://github.com/LetramChi/kofxi-port) (LetramChi)** — An independent Atomiswave static recompilation port of The King of Fighters XI.
- **Andrea Mazzoleni** for the Scale2x rules and **Hawkynt** for the ScaleNxPlus reference implementation. [Scale2x](https://www.scale2x.it/algorithm) · [ScaleNxPlus](https://github.com/Hawkynt/C--FrameworkExtensions/blob/89c3f77fb80bef1b0b5c37e44e638816a03d6541/System.Drawing.Extensions/ColorProcessing/Resizing/Rescalers/ScaleNxPlus.cs)
- **The DeSmuME team and Hyllian** for the xBRZ texture shaders adapted from PPSSPP, and **Zenju** for the xBRZ algorithm and corner coverage weights. [Shader and scaler attribution](docs/THIRD-PARTY.md#vendored-dependencies)
- **GSC2007** — For the [Rev. 3 SOCD handling](src/runtime/boot/boot_socd.h) for simultaneous opposite cardinal directions. It gives the last direction priority and inserts one neutral frame when reversing directions.
