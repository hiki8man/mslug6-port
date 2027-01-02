# Atomiswave hardware in this build

An Atomiswave is a Dreamcast mainboard with the GD-ROM side replaced by a cartridge. dream-recomp
already models the Dreamcast half (SH-4, PowerVR, AICA, Maple, G2 DMA); `framework/aw/` adds the part that
makes a cart title boot.

## Adding an Atomiswave title

Each checkout has one `game/` adapter. See [One game per checkout](single-game.md) for
initialization, cartridge preparation, translation hooks and save migration.

- [`framework/aw/`](../framework/aw/) supplies board devices. [`framework/rom/`](../framework/rom/)
  verifies the player's cartridge dump for a portable launch.
- [`game/cartridge.toml`](../game/cartridge.toml) defines the board key, payload range,
  chip names, offsets, sizes and checksums. [`game/game.toml`](../game/game.toml) defines
  the title, executable, translation inputs, entry point and storage paths.
- [`game/main.cpp`](../game/main.cpp) starts the shared launcher with the profile from
  [`game/game.cpp`](../game/game.cpp). The adapter supplies native replacements, patch
  factories, sprite annotations and [arcade settings](../game/settings/arcade_settings.cpp).
  It registers [game-specific labels](../game/i18n/translations.cpp) in the shared
  translation catalog. External locale files can override these defaults.

## Memory map (what the guest sees)

| Range | Device | Source |
|---|---|---|
| `0x00000000`–`0x0001FFFF` | BIOS flash, Macronix 29L001MC (128 KB, byte wide) | `framework/aw/aw_flash.cpp` |
| `0xA0000000`–`0xA001FFFF` | the same flash through the uncached window | resolve() maps both to physical 0 |
| `0x005F7000`–`0x005F70FF` | ROM board registers: EPR/MPR offsets, file-system indices, PIO window | `framework/aw/aw_rom_board.cpp` |
| `0x005F7400`–`0x005F74FF` | G1 DMA: GDSTAR/GDLEN/GDDIR/GDEN/GDST | `framework/aw/g1_dma.cpp` |
| `0x00600000`–`0x006007FF` | board window: coin switches, EX-IO type, counters | `framework/aw/aw_board.cpp` |
| `0x00800000`–`0x00FFFFFF` | AICA wave memory, 8 MB | `framework/runtime/include/dream/runtime/mem/dc_memory.h` |

The rest is dream-recomp's Dreamcast map, unchanged.

## ROM board

The cartridge is addressed in 64 KB-granular words. A transfer is:

1. the guest writes `AW_EPR_OFFSETL/H` (0x5F7000/0x5F7004) or the MPR file-system registers;
2. it programs G1 DMA (`GDSTAR`, `GDLEN`, `GDDIR`, `GDEN`) and writes `GDST = 1`;
3. the board decrypts 16-bit words and hands them out in 32-byte blocks;
4. the G1 engine copies them into main RAM and raises IRQ 14 (GD-ROM DMA) after the bus time.

Every word that leaves the board is decrypted with the cartridge key (`0x82` for ax3001). The raw
chips stay raw on disk. [`tools/prepare.py`](../tools/prepare.py) extracts the SH-4 program
from the decrypted EPR into `local/extracted/` for translation.

The board also verifies a checksum over the decrypted program data against the key. MAME does not
model that check, and neither does this port.

On fixed Windows drives, [read-only mappings](../framework/aw/chip_storage.h)
let local instances share pages of loose chips with at least 64 KiB visible.
The loader verifies the full file, including any hidden suffix. Close the
game before replacing these files. Set `AW_CART_STORAGE=resident` for private
copies. Archive members, first import from the root, unsupported drives and
failed mappings use private copies.

## NVRAM

The board keeps its settings in the 29L001MC and reprograms it on first boot: the AMD software
protection sequence (`AA`/`55` at `0xAAAA`/`0x5555` or `0x5555`/`0x2AAA`), then `0xA0` program,
`0x80`+`0x30` sector erase, `0x90` autoselect, `0xF0` reset. The image is
`local/nvram/aw_flash.bin` when using `--config game/game.toml`. A portable launch uses
`nvram/aw_flash.bin` beside the executable. The board stores battery-backed SRAM, including the game's
TEST settings, in `aw_flash.bin.sram.bin` next to the flash file.

On first use, the board starts with erased flash and zero-filled SRAM. For each
missing image the loader also checks `data/nvram/`, `data/save/` and `save/`
under the user directory, in that order. Subsequent writes go to `nvram/`.
To keep files from an earlier checkout, [copy them manually](single-game.md#migrating-local-files).

## Inputs

Press **Tab** to hide or restore the menu at the same row and scroll position. **Esc** cancels
an assignment or choice, goes back one level, or returns to the game from the main menu.
Up and Down wrap around the list and skip unavailable rows. Home and End jump to either end,
and Page Up and Page Down move by a screen. Left and Right adjust values. Hold them to repeat
numeric adjustments, or press Enter to open a list of choices or toggle a switch.

Press Enter on a binding to record input from the selected device. Delete or Backspace clears
that binding. Press it again to restore the default, if there is one. Clearing the keyboard
menu shortcut restores Tab immediately so the menu remains accessible.

Cart titles read the controllers through Maple and the active-low coin switch through the board
window at `0x600280`. The game's Test menu assigns actions to the numbered buttons.

| Keyboard defaults | Directions | Buttons 1–6 | Start | Coin |
|---|---|---|---|---|
| P1 | WASD | J K L U I O | 1 | 5 |
| P2 | Arrow keys | Keypad 1–6 | 2 | 6 |

`F2` sends Service and `F3` sends Test. Open **Tab → Input Settings → Game Input** and choose
**Input Device** for each player. Both can share the keyboard. Each controller can serve one
player at a time. **Combo Keys** shares that player's selection. **System Input** has its own
device selector, and keyboard shortcuts remain active when you select a controller there.
Bindings and combos are saved per device in `config.toml`. Unplugging a controller keeps its
assignment until it reconnects or you select another device. If two identical pads lack a
serial number and stable device path, reconnecting both in a different order can swap them.

Controllers without an SDL mapping appear as **(raw)**. Bind their buttons, axes and hats
manually for gameplay. Menu navigation works even before you assign controls.

| Controller | Toggle menu | Navigate | Confirm / Back |
|---|---|---|---|
| Standard gamepad | Guide or press both sticks together | D-pad or left stick | A / B |
| Raw joystick | Buttons 8 + 9 | Hat 0 or axes 0 and 1 | Button 0 / Button 1 |

## Arcade settings

**Tab → More Settings → Arcade Settings** shows the game, system, and coin settings on one
page. It uses the original TEST menu's records in Atomiswave SRAM. The selected row shows
when a setting takes effect.

| Group | Options | When the change takes effect |
|---|---|---|
| Game | Starting Lives, Difficulty, Play Time | When the game initializes a newly started player. |
| Game | Allow Continue | At the next continue check. |
| Game | Blood & Violence | Immediately for new effects. |
| Game | Show Credits/Difficulty | When the game next initializes the HUD. With both enabled, a single credit counter or the Free Play label uses the right-aligned VS P2 position. |
| System | Game Language (Japanese or English) | After restarting the game. |
| System | Advertise Sound | When the game checks whether to play sound in an attract demo. |
| Coin | Free Play | After restarting the game. |

## Metal Slug 6 patches

The launcher reads `[patches]` from `local/config.toml` for source runs or
`config.toml` beside the executable for portable runs. If the root file is
missing, the portable launcher first tries to import `data/config.toml`.
If no settings file exists, it checks `patches.toml`
in the profile directory. The [source template](../game/patches.toml) lists the defaults.
Restart the game after changing a loading patch.

Each patch owns its state in [`game/patches/`](../game/patches/). Implement the
[patch callbacks](../framework/patches/patch.h), add the source to
[`game/CMakeLists.txt`](../game/CMakeLists.txt), and register the factory in
[`game/patches/registry.h`](../game/patches/registry.h). The order of `kFactories`
sets the menu order. The launcher creates fresh patch instances on each boot.
Hooks called from the translated program share their declarations through
[`game/hooks/runtime.h`](../game/hooks/runtime.h).

The [option descriptor](../framework/runtime/include/dream/runtime/menu_option.h)
defines the control and its reset value. Use `MenuOption::toggle(true)` for an enabled
switch, `MenuOption::choice(labels, 1)` for a list whose second entry is the default,
or `MenuOption::number(60, 90, 10, 60)` for a stepped value. Choice labels are
translation keys and must outlive the menu. Keep their order stable across releases.

Left and Right toggle a switch, cycle through a list or adjust a number. Enter opens
the list or toggles a switch. Only numbers repeat when held. Delete restores the
declared default through the same path as a normal edit.

The shipped patch switches store TOML booleans. A choice stores its zero-based
index and a number stores its value. `configure` receives the validated integer
(0 or 1 for switches) and returns whether the patch is active. A live patch handles
`request_live_change` and reports its effective value through `live_value` on VBlank.
The overlay omits live patches from config saves. Arcade settings continue to use
the game's own storage and apply timing.

| Option | Shipped setting | Effect |
|---|---|---|
| `maximum_brightness` | `true` | Enables the game's DIP 3 Maximum Brightness setting. |
| `stage_2_boss_sky` | `true` | Matches the boss slope backdrop to the sky tiles at either brightness and repairs their edges. |
| `debug_menu` | `false` | Enables the game's built-in debug menu. |
| `remove_overscan_bars` | `true` | Locks the window to 480p and removes the gameplay masks. Mirrors the edges of the character select, MISSION ALL OVER, staff roll, GAME OVER and ranking backgrounds into the top and bottom 16 rows. The staff roll keeps its original text area while the scrolling blueprints and GAME OVER scanlines fill the screen. Moves credits and difficulty down one tile and the two VS title prompts up one tile. |
| `render_timing` | `true` | Starts late battle draws on TA completion while keeping the normal VBlank display swap. |
| `loading_optimization` | `true` | Controls cartridge DMA, idle yields, and guarded same-task returns together. The Simplified Chinese menu label is 加载优化. |
| `map_resource_preload` | `true` | Prepares the map animation archive index and reuses it at scripted switches. Takes effect on restart. |
| `experimental_60fps` | `false` | Targets 60 Hz updates in offline combat. The Simplified Chinese menu label is 实验性60帧. Takes effect on restart. |

[Experimental 60 FPS](../game/patches/p2_60fps.cpp) splits movement across VBlanks
and keeps discrete game events on their original clock. Scene transitions and
busy rendering queues can still use two-VBlank updates. Netplay disables the
patch for both peers and keeps the saved offline preference. Use a matching
translated core when replacing an external AOT file.

Save states do not capture every timing detail of this experiment. Start a new
game after switching modes. Expect possible differences in attack timing,
collision results and sprite display.

[Render timing optimization](../game/patches/render_timing.cpp) applies to two-VBlank
updates during gameplay and the battle demo. If the TA list becomes ready after the
first VBlank, the [translation hook](../game/hooks/render_timing.py) at `0x8C022782`
allows that task to proceed to the existing render checks. The task must belong to
the current TA callback and have a free screen buffer. Other scenes, busy buffers
and other dispatch paths keep the original wait. The completed-frame swap still runs
on VBlank. The patch reads guest state on each call, so rollback restores all timing
inputs through the existing checkpoint. Use the same setting on both peers.
Changing this setting takes effect on restart.

The board defaults to bus-rate DMA. This game's [loading optimization](../game/patches/loading_optimization.cpp)
opts into fast transfers by default and controls three paths.

- Cartridge DMA completes sooner and retains the asynchronous interrupt and busy window.
- The SH-4 idle skip advances to the next hardware event when the guest idle thread repeatedly
  yields to itself.
- During boot and gameplay, a guarded return avoids host exception unwinding when the same
  idle task resumes. The framework checks the restore address, task context, stack frame and
  both saved return addresses. A mismatch uses the ordinary dispatcher. This path preserves
  the SH-4 clock, interrupt checks and the 600-VBlank warning countdown. It does not batch
  idle dispatches. The binding is restored with local saves and rollback snapshots.

For a replaceable `core.aot`, the build checks the task restore and all three translated
call sites before exporting `ms6_guarded_idle_v1`. Cores without that marker still run
with ordinary returns. Disabling native support or the SDK `system` module also bypasses
the guarded path.

Turning off `loading_optimization` disables all three paths. With the patch enabled,
`--accurate-load` restores hardware-rate cartridge DMA and disables the idle skip. The guarded
return optimization still applies because it preserves guest timing. The flag also disables
the independent map resource preload for that run. The loading patches do not change the audio playback rate.

For older configuration files, an explicit `loading_optimization` value takes precedence.
If it is absent, any `false` among `fast_cart_dma`, `idle_skip`, and `warning_idle_return` disables
the combined patch. Otherwise the combined patch stays enabled. Saving the menu configuration
writes the new key. Map resource preload inherits `fast_section_112` unless
`map_resource_preload` is explicitly set.

To check the warning path, launch with the environment variable `DREAM_MSLUG6_WARNING_TRACE`
set. Subtract the start VBlank from the end VBlank. The result should be 600 with the patch
enabled or disabled. The trace reports deferred returns during the countdown separately
from hits and attempts outside it.
The startup log also reports whether fast or hardware-rate cartridge DMA is in use.

### Map resource preload

While a stage script waits for scrolling (`0x19`) before clearing and switching the map
animation (`0x14/ffff`, `0x14/id`), the patch uses the idle archive reader to prepare the
1,088-byte `MS6_MAPANM.afs` index. This sequence occurs before 1-1-2 and in 3-03 and 3-04.
The patch also remembers successful game opens for immediate switches such as 3-06 and 5-06.

Only a scripted animation switch can reuse the index. If Mission 5 has used the same slot
for `MS6_MAPWRI.afs`, the patch can restore the saved index once that file is closed.
A busy reader, an unknown partition or a changed animation index leaves the open to the game.
Stage initialization, reads of the actual animation data, DMA timing and audio keep their
usual behavior. A shorter wait can change where a recorded input lands, so use the same
build and patch settings for recording and replay.

Set `DREAM_MSLUG6_MAP_TRACE` (or the older `DREAM_MSLUG6_112_TRACE`) to log the VBlank
and script address. `index ready` confirms a completed read and `index resident` means
the table was already in place. Look for `index reused` at the switch, optionally preceded
by `index restored`. `native open` records a fallback.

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

## Rebuilding

Use a fresh build directory after migrating the source tree. If your MSVC configuration
disables compiler dependency tracking, touch the source files affected by any header edits
before rebuilding. Keep the generated translation units in the build tree.

## Attribution

The register and DMA behaviour follows MAME's `src/mame/sega/awboard.cpp` and
`src/mame/sega/naomig1.cpp` and the flash command set follows `src/devices/machine/intelfsh.cpp`.
Those files are BSD-3-Clause (Olivier Galibert, Andreas Naive, Aaron Giles); see
`docs/THIRD-PARTY.md`.
