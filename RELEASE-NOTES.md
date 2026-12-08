# Metal Slug 6 — Atomiswave port (clean rebuild)

A source port of Metal Slug 6 (Atomiswave, `ax3001`) built on top of upstream dream-recomp
(GPL-2.0). The Atomiswave hardware half — ROM board and its cipher, G1 DMA, BIOS flash, board
registers and the control panel — is written from MAME's BSD-3-Clause sources, not from any earlier
private port. There is no in-game menu, no binding screen and no controller overlay: the layout is
fixed and cannot be changed, not even by a file.

## What is in the box

| Path | What it is |
|---|---|
| `aw/` | Atomiswave devices: ROM board + board cipher, G1 DMA, flash, board window, SRAM, pad |
| `runtime/` | dream-recomp runtime (SH-4, PowerVR, AICA, Maple, G2 DMA) with this port's fixes |
| `render/` | Vulkan renderer: display lists, texture cache, framebuffer, background plane |
| `translator/` | SH-4 static recompiler and the game config loader |
| `games/mslug6/` | the port's game config (`mslug6.toml`, `CMakeLists.txt`, `symbols.tsv`) |
| `scripts/` | `configure-msvc.cmd` and `build-msvc.cmd` for Windows |
| `docs/atomiswave.md` | memory map, device behaviour, and the verification table |
| `docs/THIRD-PARTY.md` | third-party licences, including the MAME attribution |

Not included: cartridge data, the extracted program image, flash images and build outputs. Supply
your own dump and run `tools/prepare_ms6.py` as described in `docs/game-config.md`.

## Building

    scripts\configure-msvc.cmd            :: headless: no window, no sound
    scripts\build-msvc.cmd                :: produces build\games\mslug6\mslug6_boot.exe
    scripts\configure-msvc.cmd window     :: Vulkan renderer + SDL3 audio
    scripts\build-msvc.cmd                :: build\games\mslug6\mslug6_boot.exe with a window

Both need the dependencies under `third_party\win-deps` (Vulkan headers/loader, glslang, SDL3).
After editing a header, delete the build directory and configure again: the build sets
`CMAKE_DEPENDS_USE_COMPILER=OFF`, so ninja will not notice header changes on its own.

## Running

    build\games\mslug6\mslug6_boot.exe --config games\mslug6\mslug6.toml --max-frames 3900
    build\games\mslug6\mslug6_boot.exe --config games\mslug6\mslug6.toml --window

Use WASD or the arrow keys to move. J/K/L/U/I/O send arcade Buttons 1–6 in order, with actions
set in the game's test menu. The top-row 1 starts P1, 5 inserts a coin, F2 is Service, and F3 is Test.

## Verification (see docs/atomiswave.md for the full table)

| Check | This build | Reference |
|---|---|---|
| Cart DMAs at frame 3900 | 100 / 14,187,264 bytes | same |
| TA chunks at frame 3900 | 843,141 | 842,483 |
| Renders at frame 3900 | 2,181 | 2,180 |
| CH2 DMA at frame 3900 | 37,855 (TA 26.9 MB, texture 10.1 MB) | 37,853 |
| Video memory at frame 3388 | 8 MB, byte-identical | — |
| MODE SELECT frame 3387 | pixel-identical (sha `03fcc5036ccc486f`) | same |
| 12,000-frame soak | 8,353 renders, 50,201 ch2 DMA, 8.8 M AICA samples, no fault | — |

Reached and verified: boot, warning screen, title, MODE SELECT, SOLDIER SELECT and the first
mission, with audio running (844 key-ons over the soak).

## Licence

The port is GPL-2.0, matching upstream dream-recomp. The Atomiswave device layer follows MAME
(`src/mame/sega/awboard.cpp`, `naomig1.cpp`, `src/devices/machine/intelfsh.cpp`), which is
BSD-3-Clause (Olivier Galibert, Andreas Naive, Aaron Giles); each file says so at the top, and
`docs/THIRD-PARTY.md` repeats it.
