# Metal Slug 6 PC Port (Atomiswave Static Recompilation)

A PC static recompilation port of **Metal Slug 6** (Atomiswave `ax3001`), built on **dream-recomp**, a Sega Dreamcast static recompilation framework. This port extends the framework to support Atomiswave cartridge hardware and includes Vulkan rendering, SDL3 audio and input, and a MAME-style Dear ImGui menu.

The port already supports a full playthrough, and development is ongoing.

> **AI-Assisted Development Notice:** This project was developed with extensive use of AI.
>
> **Legal Notice:** This repository contains **no copyrighted game assets, ROMs, BIOS, or decrypted game binaries**. You must supply your own legally obtained MAME `mslug6` Atomiswave ROM dump.

## Features

- **Static recompilation** of the game's SH-4 code to C++20 at build time, with Atomiswave hardware emulation and Vulkan PVR rendering.
- **MAME-style Dear ImGui overlay (`Tab`) with i18n**:
  - Built-in **English** (default), **Simplified Chinese**, and **Traditional Chinese**, switchable live from the main menu, with optional external `locales/*.toml` overrides/extensions.
  - Live translucent menu (does not pause gameplay) with automatic window DPI/resolution scaling.
  - Full 1P & 2P keyboard/gamepad remapping (`System Input`, `Game Input`) and 2-level **Combo Key** mapping (`Combo Keys`, 4 slots per player).
  - Independent Pause toggle (`~`) with 50% dim overlay and audio pause.
  - Top-right ImGui window FPS / emulation speed HUD (`F10`, e.g. `59.94/60fps 100%`) and one-click soft restart (`Restart Game`).
  - **Arcade Settings** groups game rules, including Blood & Violence, system settings, and Free Play on one page. Changes use the original TEST menu's NVRAM.
- **Unified `config.toml` & runtime patches**:
  - Language, patches (`[patches]`), and input bindings (`[input]`) are all stored in a single `config.toml` (with automatic one-time migration from legacy `patches.toml` / `bindings.txt`).
  - **Maximum Brightness** (`maximum_brightness`): reliably applies DIP 3 100% brightness while preserving fades.
  - **Crop to 448p** (`crop_448p`): optional 640×448 (10:7) overscan crop with automatic window aspect ratio adjustment.
  - **Loading Optimization** (`loading_optimization`) speeds up cartridge transfers and reduces idle-thread overhead during loading and the boot warning countdown.
  - **1-1-2 Map Preload** (`fast_section_112`) independently opens the 1-1-2 map animation archive during 1-1-1 and reuses it at the transition.
- **Automatic ROM extraction & decryption**: drop `mslug6.zip` (or the 5 raw chips) into `data/` next to `MetalSlug6.exe` — on first launch it verifies CRC32, extracts & decrypts the payload automatically, cleans up the source archive, and boots directly.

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
│   ├── render/                # Vulkan PVR renderer + MAME Dear ImGui overlay
│   ├── runtime/               # SH-4 runtime, AICA, Holly, Maple, boot launcher & patches
│   └── translator/            # SH-4 → C++ static recompiler (dream-translate)
├── tests/                     # SH-4 emitter & unit tests
├── third_party/               # Dear ImGui, doctest, toml++, libchdr (with miniz)
└── tools/                     # Build helpers & Windows release packager
```

## Building from Source

1. Prepare the ROM payload for translation:
   ```bash
   python tools/prepare_ms6.py --roms <path-to-mslug6-chips>
   ```
   Place the 5 raw chips (`ax3001p01.fmem1`, `ax3001m01.mrom1`–`mrom4`) in `src/game/cart/`.
2. Configure & build with CMake (C++20, Vulkan SDK, SDL3, `glslc`):
   ```bash
   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
   cmake --build build --target mslug6_boot --parallel
   ```
3. Run:
   ```bash
   ./build/src/game/mslug6_boot --config src/game/mslug6.toml --window
   ```
4. Package a Windows release (`dist/MetalSlug6/`):
   ```powershell
   pwsh -File tools/package_release.ps1 -BuildDir build-win
   ```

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
- **GSC2007** — For the [Rev. 3 SOCD handling](src/runtime/boot/boot_socd.h) for simultaneous opposite cardinal directions. It gives the last direction priority and inserts one neutral frame when reversing directions.
