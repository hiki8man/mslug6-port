# Metal Slug 6 PC Port (Atomiswave Static Recompilation)

A native PC static recompilation port of **Metal Slug 6** (Atomiswave `ax3001`), built on a clean SH-4 static translator, Dreamcast/Atomiswave runtime, Vulkan PVR renderer, SDL3 audio/input backend, and an integrated MAME-style Dear ImGui menu.

> **AI-Assisted Development Notice:** This project was developed with extensive use of AI.
>
> **Legal Notice:** This repository contains **no copyrighted game assets, ROMs, BIOS, or decrypted game binaries**. You must supply your own legally obtained MAME `mslug6` Atomiswave ROM dump.

## Features

- **Native 60 fps execution** with static SH-4 → C++20 recompilation and Vulkan PVR hardware rendering.
- **MAME-style Dear ImGui overlay (`Tab`)**:
  - Live translucent menu (does not pause gameplay) with automatic window DPI/resolution scaling.
  - Full 1P & 2P keyboard/gamepad remapping (`系统按键设置`, `游戏按键设置`) and 2-level **Combo Key** mapping (`组合键设置`, 4 slots per player).
  - Independent Pause toggle (`~`) with 50% dim overlay and audio pause.
  - Top-right ImGui FPS / speed HUD (`F10`, `nfps xxx%`) and one-click soft restart (`重启游戏`).
- **Runtime patches (`补丁设置` / `patches.toml`)**:
  - **血腥效果** (`blood_violence`): restores red blood and burning special death animations.
  - **最大亮度** (`maximum_brightness`): reliably applies DIP 3 100% brightness while preserving fades.
  - **裁剪画面为448p** (`crop_448p`): optional 640×448 (10:7) overscan crop with automatic window aspect ratio adjustment.
  - **卡带快速读取 / 空转加速跳过 / 1-1-2 地图加载优化**: eliminates hardware DMA stalls and map-load stutters.
- **Portable single-folder release mode**: drop `mslug6.zip` (or the 5 raw chips) into `data/` next to `MetalSlug6.exe` — the launcher verifies CRC32, extracts & decrypts automatically, cleans up the source archive, and boots directly.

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
4. Package a portable Windows release (`dist/MetalSlug6/`):
   ```powershell
   pwsh -File tools/package_release.ps1 -BuildDir build-win
   ```

## License & Third-Party Notices

Licensed under **GPL-2.0** (see [LICENSE](LICENSE)). See [docs/THIRD-PARTY.md](docs/THIRD-PARTY.md) for all vendored libraries and hardware documentation attributions.

## Acknowledgements

Special thanks to the following projects and their contributors for their hardware documentation, emulation research, and recompilation inspiration:

- [MAME](https://github.com/mamedev/mame)
- [Flycast](https://github.com/flyinghead/flycast)
- [DEmul](https://github.com/p1pkin/demul) ([Official Site](https://demul.emulation64.com/))
- [nullDC](https://github.com/skmp/nullDC-v1)
- [dream-recomp](https://github.com/phobos665/dream-recomp)
- [kofxi-port](https://github.com/LetramChi/kofxi-port)
- GSC2007
