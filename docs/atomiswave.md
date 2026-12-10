# Atomiswave hardware in this build

An Atomiswave is a Dreamcast mainboard with the GD-ROM side replaced by a cartridge. dream-recomp
already models the Dreamcast half (SH-4, PowerVR, AICA, Maple, G2 DMA); `src/aw/` adds the part that
makes a cart title boot.

## Adding an Atomiswave title

- `dream::aw` supplies the board devices. The game provides the raw chip filenames, mapped
  offsets and sizes, plus the cartridge key and optional flash save path. List the chips in
  ascending address order, starting with the boot ROM at offset zero. Empty ranges read as zero.
- `dream::boot` supplies the launcher, window loop and patch hooks. A game's `GameProfile` supplies
  the cartridge layout and patch factories, and can provide portable ROM preparation and a native
  replacement switch. Use `src/game/mslug6_main.cpp` and `src/game/cart.h` as examples.
- Link the new game's statically translated program into its own executable and supply its own
  translation TOML and save directory. Title-specific ROM validation, native replacements and patches
  belong with that game. Additional board variants may need new device behavior in `src/aw/`.

## Memory map (what the guest sees)

| Range | Device | Source |
|---|---|---|
| `0x00000000`–`0x0001FFFF` | BIOS flash, Macronix 29L001MC (128 KB, byte wide) | `aw/aw_flash.cpp` |
| `0xA0000000`–`0xA001FFFF` | the same flash through the uncached window | resolve() maps both to physical 0 |
| `0x005F7000`–`0x005F70FF` | ROM board registers: EPR/MPR offsets, file-system indices, PIO window | `aw/aw_rom_board.cpp` |
| `0x005F7400`–`0x005F74FF` | G1 DMA: GDSTAR/GDLEN/GDDIR/GDEN/GDST | `aw/g1_dma.cpp` |
| `0x00600000`–`0x006007FF` | board window: coin switches, EX-IO type, counters | `aw/aw_board.cpp` |
| `0x00800000`–`0x00FFFFFF` | AICA wave memory, 8 MB | `runtime/include/dream/runtime/mem/dc_memory.h` |

The rest is dream-recomp's Dreamcast map, unchanged.

## ROM board

The cartridge is addressed in 64 KB-granular words. A transfer is:

1. the guest writes `AW_EPR_OFFSETL/H` (0x5F7000/0x5F7004) or the MPR file-system registers;
2. it programs G1 DMA (`GDSTAR`, `GDLEN`, `GDDIR`, `GDEN`) and writes `GDST = 1`;
3. the board decrypts 16-bit words and hands them out in 32-byte blocks;
4. the G1 engine copies them into main RAM and raises IRQ 14 (GD-ROM DMA) after the bus time.

Every word that leaves the board is decrypted with the cartridge key (`0x82` for ax3001). The raw
chips stay raw on disk; the firmware image used for translation is the EPR sliced and decrypted by
`tools/prepare_ms6.py`.

The board also verifies a checksum over the decrypted program data against the key. MAME does not
model that check, and neither does this port.

## BIOS flash

The board keeps its settings in the 29L001MC and reprograms it on first boot: the AMD software
protection sequence (`AA`/`55` at `0xAAAA`/`0x5555` or `0x5555`/`0x2AAA`), then `0xA0` program,
`0x80`+`0x30` sector erase, `0x90` autoselect, `0xF0` reset. The image lives at
`games/mslug6/save/aw_flash.bin`; a missing file means an erased chip, which is what the board sees
out of the box.

## Inputs

Cart titles read the controllers through Maple and the active-low coin switch through the board
window at `0x600280`. WASD and the arrow keys send directions. J/K/L/U/I/O send arcade Buttons 1–6
in order. The top-row 1 starts P1, 5 inserts a coin, F2 sends Service, and F3 sends Test. The game's Test menu
controls the actions assigned to the numbered buttons. The launcher always installs the fixed
keyboard layout from `Bindings::defaults()`.

## Metal Slug 6 patches

The launcher reads the optional [`patches.toml`](../games/mslug6/patches.toml) beside
the game TOML at startup. Restart the game after an edit. Each patch has its own source file in
[`runtime/boot/patches/`](../runtime/boot/patches/).
To add a patch, implement the relevant hooks from `patch.h` in a new source file, add its
factory to `kPatchFactories` in `patches.cpp`, and list the source in the `dream_boot_patches`
CMake target. The registry uses the patch's own key and default for configuration.

| Option | Shipped setting | Effect |
|---|---|---|
| `blood_violence` | `true` | Enables red blood and full special death animations (such as burning soldiers). |
| `maximum_brightness` | `true` | Enables the game's DIP 3 Maximum Brightness setting. |
| `fast_cart_dma` | `true` | Shortens cartridge transfers while preserving asynchronous completion. |
| `idle_skip` | `true` | Advances to the next hardware event when the idle thread repeatedly yields to itself. |
| `fast_section_112` | `true` | Opens the 1-1-2 map animation archive during 1-1-1 and reuses its partition at the transition. |

`--accurate-load` disables the three loading patches for that run. The brightness setting is
independent of loading speed.

## Where this build stands

Verified against a reference emulator run frame by frame (same seed, same flash image, same
scripted input):

| Check | This build | Reference |
|---|---|---|
| Cart DMAs at frame 3900 | 100 / 14,187,264 bytes | 100 / same |
| TA chunks at frame 3900 | 843,141 | 842,483 |
| Renders at frame 3900 | 2,181 | 2,180 |
| CH2 DMA at frame 3900 | 37,855 (TA 26.9 MB, texture 10.1 MB) | 37,853 / same split |
| Flash programming at boot | 32,768 programs, 2 sector erases | same |
| Video memory at frame 3388 | 8 MB, byte-identical | — |
| MODE SELECT frame 3387 | pixel-identical (sha 03fcc5036ccc486f) | same |
| TA stream at frame 3380 | 7,008 bytes, identical | — |
| AICA at frame 7000 | 62 key-ons, 2.39 M non-zero samples, DSP running | same |
| 12,000-frame soak | 8,353 renders, 50,201 ch2 DMA (220 MB TA), 8.8 M AICA samples, 151 cart DMAs, no fault | — |

Screens reached in the window build with `--press coin@2900,start@3100,start@3400`: title,
MODE SELECT, SOLDIER SELECT and the first mission. Audio and the fixed control layout are live
throughout.

## Rebuild after touching a header

`configure-msvc.cmd` sets `CMAKE_DEPENDS_USE_COMPILER=OFF`, so a header change is not noticed by
ninja: the object files that include it stay as they were. The symptom is a binary that renders or
behaves like an older revision of the tree, which is exactly how the MODE SELECT backdrop looked
missing for several rounds. After editing a header, either touch the `.cpp` files that include it
or delete the build directory and configure again. The release binaries in `build/` and `build-win/`
were produced from a clean tree, and with a clean tree the MODE SELECT frame matches the reference
pixel for pixel.

## Attribution

The register and DMA behaviour follows MAME's `src/mame/sega/awboard.cpp` and
`src/mame/sega/naomig1.cpp` and the flash command set follows `src/devices/machine/intelfsh.cpp`.
Those files are BSD-3-Clause (Olivier Galibert, Andreas Naive, Aaron Giles); see
`docs/THIRD-PARTY.md`.
