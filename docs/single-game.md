# One game per checkout

A checkout builds one Atomiswave title. Each release pairs translated SH-4 code with
a matching game profile. See [Windows package formats](framework-aot.md).
Changing the cartridge at launch cannot select a different title.

**Building Metal Slug 6?** This repository already contains its adapter in `game/`.
Go straight to [cartridge preparation](../README.md#prepare-the-rom-data).
Use the steps below when starting a different port.

## Start with an empty game directory

Use a separate project copy with the shared framework, translator, tools, dependencies
and build files. Leave `game/` empty or absent. Keep the existing port, local data and
build outputs in the original checkout. The initializer refuses to merge with any
existing files in `game/`. Run the commands from the new project root.

Use Python 3.11 or newer. Manifest validation and profile generation use the standard
library. Install NumPy before reading an encrypted cartridge or preparing the program.

```sh
python -m pip install numpy
```

### Describe the cartridge

Supply your own lawful dump, either loose chips in one directory or a ZIP containing
the chips with their original filenames. The examples use `local/rom/` and a separate
manifest at `local/layout.toml`. Build the manifest from the board layout and information
for your cartridge revision. It contains metadata only.

| TOML field | Meaning |
| --- | --- |
| `key` | Board cipher key, an integer from 0 through 255. |
| `payload_offset` | Byte offset of the SH-4 program in the decrypted boot chip (EPR). |
| `payload_size` | Program length in bytes. The program must fit in that chip. |
| `[[chips]].name` | Unique chip filename without a directory. Matching ignores case. |
| `[[chips]].offset` | Byte address of the chip on the cartridge bus. |
| `[[chips]].size` | Size of the raw chip in bytes. |
| `[[chips]].crc32` | Unsigned CRC32 of the raw chip before decryption. |

Put the three top-level integers first, then one `[[chips]]` table per chip. List the
EPR first at offset zero. Use even offsets and positive even lengths, with no overlapping
chip ranges. TOML accepts decimal and hexadecimal integers. The manifest supplies the
layout and key even when the tool reads the entry point from the boot header.

### Initialize the adapter

Choose a lowercase ID beginning with a letter and containing only letters, digits and
underscores. It becomes the target prefix and the default executable name. The examples
use `demo` throughout. Run **one** of these two commands.

To verify all chips and read the entry point from the boot header, use the directory
containing the dump or pass the ZIP path directly.

```sh
python tools/awtool/main.py init --id demo --cartridge local/layout.toml --roms local/rom
```

To initialize before the dump is available, provide the known SH-4 entry explicitly.
Replace the example addresses and title with values for your game.

```sh
python tools/awtool/main.py init --id demo --cartridge local/layout.toml --entry 0x8c010002 --load-address 0x8c010000 --title "Demo" --region JP
```

The load address defaults to the entry point. Supply `--load-address` in either form
when execution starts inside the loaded image. The title defaults to the header title
when available, then to the ID. The region defaults to `JP`. If both `--entry` and
`--roms` are supplied, they must agree.

The initializer copies the manifest to `game/cartridge.toml` and creates `game/game.toml`,
`CMakeLists.txt`, `main.cpp`, `game.h` and `game.cpp` in `game/`. It leaves the dump in
place. The generated adapter has no game-specific patches or native replacements.

## Prepare and compile

```sh
python tools/prepare.py --list
python tools/prepare.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DDREAM_RENDERER=OFF
cmake --build build --target demo_boot --config Release --parallel
```

Both preparation commands default to `local/rom/`. If your dump lives elsewhere,
pass the same `--roms` path to each command. `--list` validates the input without
writing files. Preparation verifies sizes, checksums, header, entry and program range,
places missing chips in `local/rom/` and writes `local/extracted/demo_payload.bin`.
The optional `--decrypted` flag also writes individual decrypted chips to
`local/decrypted/`. Keep all these files and generated C++ out of version control.

CMake reads both TOML files and creates `game/profile/` **inside the build directory**.
It contains `aw_project.h`, `project.cmake` and `project.json`. With no prepared payload,
CMake still exposes the handwritten `aw_game_support` target. Configure again after
preparation to enable `demo_boot`. Use `-DAW_BUILD_GAME=OFF` to skip the adapter entirely.

For a single-configuration build on Linux, start with a short headless run.

```sh
./build/game/demo_boot --config game/game.toml --max-frames 600 --suggest-config local/suggested.toml
```

On Windows, use the corresponding `demo_boot.exe` under `build/game/` or
`build/game/Release/`. Inspect the run report and suggestions. Review missing indirect
call targets for `[functions].extra` and copied code regions for `[[relocations]]` in
`game/game.toml`. Rebuild and repeat with inputs that cover additional paths.
A generated adapter alone cannot establish that the game boots or plays correctly.

For windowed builds, follow the [platform instructions](../README.md#building-from-source)
with your own target name. Launch with `--config game/game.toml --window` to use the
source tree's `local/` files. A launch without `--config` uses the embedded profile and
`data/` beside the executable for the cartridge. The Windows packager reads the
generated `project.json`, includes `data/core.aot` only for external AOT packages
and refuses a nonempty output directory.

The launcher accepts different data paths in `--config`. The game ID, entry point,
load address and link address must match the profile linked into the release.
Rebuild after changing the memory map. The loader checks the program length against
`payload_size`, verifies that the image fits in one main RAM mirror and checks that
the entry points to a complete instruction inside it.

## Where game-specific work belongs

- `framework/` owns the board, runtime, portable cartridge preparation, launcher,
  renderers, UI and patch interface. Put reusable hardware behavior here.
- `game/main.cpp` passes `game::profile()` to `dream::boot::run_game`. Start with
  `dream::project::kProfile` in `game/game.cpp` and attach callbacks for this title's
  patch factories, native switch, arcade settings or sprite tags as needed.
- The sound menu is opt-in. Set `show_master_volume` to expose just the master
  slider or register `audio_sources` for all four controls as MS6 does. Sprite filters require a `sprite_layout`, `enable_sprite_tags`,
  `capture_sprite_tags` and a compatible renderer. Patch and cheat menus appear
  independently when the adapter supplies entries for them.
- Keep reusable routines in [`framework/native/`](native-helpers.md). MS6 binds
  guest addresses in `game/native/overrides.def` and supplies game-specific
  arguments in `game/native/bindings.cpp`. Other games can omit these bindings.
- `game/game.toml` defines the program, discovery hints, optional symbol file and
  relocations. Keep guest addresses, workarounds and assets specific to the title out
  of the shared launcher. Recheck the memory map and chip layout for each board variant.
- `game/CMakeLists.txt` calls [`aw_add_game()`](../cmake/AwGame.cmake). Its default
  compiles one translated part. Add handwritten sources with `SOURCES`, link targets
  with `LIBRARIES`, and pair `HLE_DEFS` with `HLE_NAMESPACE` for native replacements.

### Startup and frame processing

In [`framework/boot/`](../framework/boot/), `boot_main.cpp` coordinates each boot
and restart. The [session adapter](../framework/session/machine_adapter.cpp)
maps each profile to a [machine configuration](../framework/machine/config.h).
The [machine layer](../framework/machine/) runs the board, dispatches translated
code and captures checkpoints. [Shared video code](../framework/video/) owns
the render queue and snapshots.

For a windowed run, `window_run.cpp` selects the renderer. The guest callbacks in
`video/guest_video.cpp` queue draws and display snapshots, sample input and pace the
guest clock. `boot_window.cpp` handles events and schedules the [rendering work](runtime-render.md#shape-of-the-code).

[`test_boundaries.py`](../tools/tests/test_boundaries.py) checks C++ includes and
graphics namespaces. The framework and translator must stay independent of `game/`,
rendering must stay independent of `boot/`, and the launcher and menu logic use
shared interfaces without SDL or graphics driver headers. Run
`ctest --test-dir build -C Release -R tools.unit` without a cartridge dump.

### Translation hooks run before splitting

For an adapter that needs translation-time changes, provide a Python module under
`game/hooks/`. Export `apply(source: str) -> str` and register the module and its helper
dependencies. For example, an adapter with both of these files could use

```cmake
include("${DREAM_ROOT}/cmake/AwGame.cmake")
aw_add_game(
  PARTS 4
  HOOK hooks/apply.py
  HOOK_DEPS hooks/helpers.py
)
```

`tools/translate.py` runs `dream-translate`. The splitter calls the hook once on the
complete main C++ unit before dividing it at function boundaries. Relocation units
remain separate. Match the intended functions and fail on unexpected patterns so that
a translation change cannot silently disable a fix. File names and part numbers can
change when discovery changes. Never edit the generated files under `build/game/gen/`.
Metal Slug 6 uses `game/hooks/apply.py` to insert `game/hooks/runtime.h` and apply
the individual transformations. The header shares declarations between generated
calls and their handwritten implementations. The splitter then produces 16 parts.

## Migrating local files

Close the game and keep a backup. For the **same title and revision**, copy the old
`src/game/cart/` contents to `local/rom/`, or pass the old chip directory to
`tools/prepare.py --roms`. Regenerate the payload and use a new build directory.

Copy the old `src/game/config.toml` to `local/config.toml` if you want to keep your
menu preferences. Manually copy the flash and SRAM files from the old `src/game/nvram/`
or older `src/game/save/` into `local/nvram/`. For a portable package, copy them into
`nvram/` next to the executable. Keep a newer destination file if one already exists.
The tools do not search old checkouts or copy saves between source and portable builds.
