# Quick save and load

Open **Tab → Save States** to manage nine slots. Use Left and Right on
**Current slot** to cycle between 1 and 9, or select a numbered row with Enter.
Changing the selection leaves the game and all snapshots untouched. The list
shows the current slot, local modification times and empty or pending slots.

Choose **Save state** or **Load state** in the menu. During play or pause,
**F7** overwrites the current slot without confirmation and **F8** loads it.
The shortcuts are disabled while the menu or a binding prompt is open.
Holding a key does not repeat the operation. Loading an empty slot displays
a message and leaves the game running in its previous state.
**Previous Save Slot** and **Next Save Slot** are unbound by default. Bind
them to a keyboard or gamepad under **Input Settings → System Input**.

| Launch mode | File |
| --- | --- |
| Portable package | `states/slotN.state` beside the executable |
| Source build with `--config game/game.toml` | `local/states/slotN.state` |

The game creates the folder on the first successful write. A custom profile uses
the directory containing its settings file as the parent of `states/`.
`N` is a digit from 1 through 9. The file `states/current` remembers the digit
between runs. A missing or invalid selection defaults to 1.

When upgrading a portable package, keep `data/states/`. The loader checks
`states/` first for **each** slot and for `current`. Only a missing file falls
back to `data/states/`. A damaged or incompatible primary takes precedence.
All new writes go to `states/`. A compatible slot with the same identity
can be loaded from the old directory without moving it.

## What happens when saving

During paced play, F7 saves at the first resumable SH-4 dispatch after the
next scan-out. While the guest copies machine state, the renderer finishes
earlier work and captures the displayed game image at its internal resolution.
F8 can use the pair as soon as both captures succeed.

The host waits only for the time left before the original VBlank deadline.
This may sample controls earlier in that interval. Audio keeps playing from
the queue. A capture that exceeds the available time can still delay a frame.
Paused and unthrottled saves do not wait for another scan-out.

A single background worker compresses the machine and video buffers separately
with the bundled miniz library at level 1. It writes a temporary file beside the
slot, closes it, then replaces the destination. Each request carries the selected
number. Rapid saves to the same slot can replace a waiting job. Saves to other
slots stay queued. Normal exit, restart and renderer changes drain the queue.
Wait for **Slot N saved to disk** before copying the file or terminating the process.

The offline window asks the worker to read, validate and decompress the current
slot at startup and whenever the selection changes. Queued saves take priority.
Rapid changes replace the pending read with the latest selection. Opening the
menu only needs file metadata.

The worker keeps up to two decoded machine and frame pairs within a combined
96 MiB budget. The active restore state and pending writes have separate
lifetimes and can share those buffers. The file cache checks size and modification
time before reuse. Saving invalidates the old entry immediately. A newer save
takes priority over any disk read already in progress.

F8 reuses the active pair, picks up a pending save or waits for a matching read
in progress. A cache miss still costs a full disk read and decompression. Files
too large for the cache can be loaded on demand. If writing fails, the new
snapshot stays in memory for this boot. An older successfully written file can
still be loaded after restart.

A save contains game data and is private to the player. Keep it out of Git and
release packages. Use local files you trust. CRC32 detects accidental corruption
and does not authenticate a file.

## Restoring a full snapshot

- Save the continuation PC separately from the CPU registers. Capture the 16 MiB
  main RAM, 8 MiB VRAM, 8 MiB audio RAM, other mapped memory, device state, timers,
  cartridge position, patches and pending graphics work. The installed game
  and cartridge remain necessary to continue playing.
- Recreate the restore operations against the new machine. The temporary pointers,
  callbacks, renderer handles and C++ containers belong to the current process.
  Validate the event count and ordered names, and bind pending event deadlines
  by registration index so that identically named DMA channels remain distinct.
- Preserve the displayed RGBA frame separately. GPU-rendered frames can remain on
  screen across several VBlanks without ever being copied back to guest VRAM.
  This also preserves the paused image until the next draw.
- Check the machine stream and video layout before switching the live state.
  Drop queued presentations and stale audio, refresh the VRAM views, clear input
  edges and restart pacing at the restored clock. Host settings stay local.
- Restore the guest-visible SRAM and flash. The battery image used by the normal
  NVRAM save path retains newer settings across a load. Subsequent board writes
  continue to update the persistent copy.

### Restoring picture and sound

When loading during play, the window presents the checked RGBA image while
the guest restores the machine. Loading during pause keeps the paused display
until play resumes. The first new draw replaces the saved picture.

After a successful offline load, the SDL stream stays paused while the restored
AICA produces three fresh blocks of 512 stereo frames, about 35 ms at 44.1 kHz.
Playback then resumes at normal speed. Saving, ordinary pause and rollback
netplay keep their existing audio behavior.

### File format and compatibility

The 40-byte little-endian header starts with `AWSTATE\0`, a 32-bit format version
and a 64-bit compatibility identifier. Four 32-bit lengths describe the machine
and video streams, each with its original and compressed length. The final
32-bit field is the CRC32 of the preceding 36 bytes and both compressed streams.
Two zlib streams follow in that order. The video stream begins with a 40-byte
`VID1` header followed by the displayed pixels when present.

Use the same game, executable architecture and loading patch settings. Keep
separate copies for x86 and x64. The identity includes the machine schema,
compiler family/version, pointer width, linked game profile, cartridge manifest
and presence of sprite state. Native register layouts make this a build-dependent
format. Bump the machine schema when their layout, serialized order or meaning
changes. Keep the old build and its slots when switching compilers. Matching
CPU architecture alone does not make MSVC and MinGW saves interchangeable.

Offline saves use the compact AICA envelope layout. The loader also accepts
the interim layout with four extra bytes per channel when the rest of the
snapshot matches. It rebuilds cached attack rates from restored state.
Netplay uses its own checkpoint layout and never imports a local slot.

### Upgrading a compatible x64 save

The x64 MSVC build recognizes the earlier save profile from before the
Mission 5-06 translation entry was added. The game registers that specific
source and destination pair. Unknown profiles and cross-architecture saves
still fail the compatibility check.

Loading an approved old slot restores the game first. After the machine and
video both pass validation, the worker backs up a primary slot in place
as `slotN.state.bak`, verifies the copy byte for byte and replaces the same
slot with the current format. The slot number stays selected. A matching
backup can be reused after an interrupted upgrade. A different backup or a
write failure leaves the old slot intact and displays an upgrade warning.
A changed primary file also cancels the upgrade. For a slot read from
`data/states/` the original file serves as the backup. The upgraded copy
goes into `states/` only if no primary has appeared in the meantime.
Opening the menu or prefetching a slot never starts an upgrade.

To recover the original, close the game, keep a copy of the current slot
and copy the backup back to `slotN.state` for the earlier build. A normal
save with F7 still overwrites the selected slot.

## Validation of the full snapshot

A standalone test linked against the headless, x64 window and x86 window builds
used separate writer and reader processes. Each build saved nine checkpoints
from boot through the first mission. For each checkpoint, the test replayed the
next 120 VBlanks and compared the SH-4 state and continuation PC, all three
memory banks, submitted TA commands and generated stereo samples against an
uninterrupted run. All 27 comparisons matched.

For the nine-slot menu, the x64 and x86 console probes each wrote nine different
checkpoints to slots 1 through 9 in one session. A fresh process started with
slot 9 selected and loaded all nine files. All 18 continuations matched over
120 VBlanks. Automated menu tests exercise wrapping, direct selection, held keys
and returning to the same page. Storage tests cover rapid overwrites across
slots, invalid selections, failed writes, empty slots and damaged files.

The test supplied a fixed 640×480 RGBA image from an earlier capture and checked
the decoded pixels. It did not measure live GPU readback, presentation or the
host audio device. These local first-mission figures include that image.

| Build | File size | Median capture and enqueue | Median first load |
| --- | ---: | ---: | ---: |
| x64 | 8.24–8.33 MiB | 7.3 ms | 111.9 ms |
| x86 | 8.24–8.33 MiB | 9.5 ms | 132.5 ms |

Capture timing excludes background compression and writing. Bigger internal
resolutions and different filters can add to both file size and capture time.

### Windowed load latency

A separate x64 Direct3D 11 first-mission test measured the interval from the
load request to the first presentation of the saved picture in the application.
The figures exclude monitor latency. Each row compares eight baseline loads
with sixteen loads using the new path.

| Case | Previous median | New median | New median to finish restoring the machine |
| --- | ---: | ---: | ---: |
| Reload the active slot | 13.54 ms | 2.57 ms | 6.41 ms |
| Alternate two saved slots | 119.28 ms | 2.65 ms | 6.11 ms |

After a restart, the selected slot took 2.92 ms to display after prefetch.
A first request for an uncached slot took 110.48 ms. These are individual
measurements on the same machine. Across 36 loads, the initial audio samples
matched the baseline and SDL reported zero underflow requests in the first
eight VBlanks after each load. The test used SDL's dummy audio driver and
did not measure a physical device.

## Future discussion – referencing immutable resources

The current file stores the complete snapshot. A separate experiment explored
replacing reproducible pages with references to reduce disk usage. These numbers
describe the experiment and use Zstd level 1 for comparison. The game ships with
a Zstd decoder through libchdr. The experiment used an external encoder. The
current save writer uses miniz and has no external compression dependency.

| Median machine payload | Full | With references | Full + Zstd | References + Zstd |
| --- | ---: | ---: | ---: | ---: |
| Attract demo | 34.44 MiB | 8.96 MiB | 7.63 MiB | 1.89 MiB |
| First mission | 34.44 MiB | 9.24 MiB | 7.74 MiB | 2.08 MiB |

The comparison sampled two headless runs with ten checkpoints each, including
startup. The table uses the seven later checkpoints per run. It excludes the
display image and file header. Each reference result includes the 32 KiB page
table. The first mission's uncompressed 9.24 MiB includes 2.816 MiB of main
RAM, 3.480 MiB of VRAM, 0.508 MiB of audio RAM and 2.438 MiB of other state.

### How the experiment worked

1. Split the three main memory banks into 8,192 pages of 4 KiB each. Keep a
   32-bit entry per page indicating zero fill, a boot-image offset, a cartridge
   offset, or inline bytes.
2. Index the initial memory image and decrypted cartridge ranges actually seen
   during transfers. Use a fingerprint to find candidates, then compare the
   full page byte for byte before emitting a reference. Keep any unmatched page.
3. Reconstruct referenced pages from the initial image or the cartridge at the
   recorded offset. Check all 32 MiB against the original. All 20 samples matched.
   Rebuilding the three banks alone took about 40 ms in the later samples.
4. Retain mutable audio buffers, DSP history, envelope and decoder state. A track
   ID and playback position alone cannot recover guest-written audio RAM.
   Textures can also change after upload. Replaying the displayed frame requires
   the original draw-time VRAM, registers, palette, sprite tags and patch state.

Before adopting references, measure index cost, peak memory and time to first
frame after a cold load. Validate later missions, branching routes, bosses, both
players and mid-transfer saves. Require matching source content and reject
missing dependencies before applying state. Keep an independent full-snapshot
reader for existing files if a future format introduces references.
