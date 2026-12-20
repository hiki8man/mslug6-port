# LAN netplay integration

**Status — Windows x64 direct IP trial.** The standalone executable uses the
[pinned GekkoNet sources](../third_party/GekkoNet/UPSTREAM.txt). It supports
a headless session and an optional DX11 window with SDL3 playback. The
offline application has no LAN menu.

The goal is to bring the tested session into the normal build while preserving
offline play, personal saves and the original game's input timing. Each player
prepares their own matching game data locally. The first milestone targets a
trusted IPv4 LAN with direct IP entry. It needs no GNS, chat, matchmaking or
public relay.

## Build and check the core

From the repository root, use a Windows x64 MSVC developer prompt with
CMake, Ninja and Python 3.11 or newer. Prepare your own legally dumped game
data with the usual [local preparation steps](../README.md). Use a separate
build directory because the online runtime tracks guest writes. The default
build leaves `DREAM_NETPLAY` off.

```powershell
cmake -S . -B build-net -G Ninja -DCMAKE_BUILD_TYPE=Release -DDREAM_RENDERER=OFF -DDREAM_NETPLAY=ON -DDREAM_BUILD_TESTS=ON -DCMAKE_DEPENDS_USE_COMPILER=OFF
cmake --build build-net --target dream_netplay_tests
ctest --test-dir build-net -R netplay.history --output-on-failure
cmake --build build-net --target mslug6_lan
.\build-net\game\mslug6_lan.exe --verify --start 8700 --steps 600
python -B framework/netplay/tests/loopback.py build-net/game/mslug6_lan.exe
```

The history tests need no cartridge. The executable target appears after
preparation and configuration. The headless driver cold boots the board with
a fixed RTC seed, no personal flash or SRAM path, and the built-in patch
defaults. It runs locally until the dispatch following VBlank `--start - 1`
(default start 2400). Select a point after boot where the guest returns to
the dispatcher every VBlank. The driver stops if a boundary is missed.

If a translated loop delays the next dispatch, the game adapter can opt in
to a safe pause. After three quarters of a VBlank period the SH-4 may yield
at a verified PC and return address with a translated resume label. Pending
device events and interrupts run first. The guard lives in the game adapter
and never advances the guest clock. Snapshots still use the outer dispatcher.

- `--verify` checks groups of up to six VBlanks. It injects incorrect 2P
  inputs, undoes those steps and compares the complete initial snapshot.
  Replaying the resolved inputs without tracking must reproduce every TA
  and PCM result and the full final snapshot. `retained_bytes` counts the
  retained device-page payload and delta capacities. Scratch buffers, source
  hints, verification snapshots and process overhead are excluded.
- The Python check starts a reference and two connected UDP sockets on
  127.0.0.1. It checks final confirmation, inputs, TA commands, PCM and full
  state against the reference. Its default test adds 24 ms of one-way delay
  and uses D2 on each seat with RA1. Exact rollback counts vary by scheduling.
  No public network or external worktree is needed.
- Both commands accept `--replay-input FILE` for a recorded 1P run and
  `--d1`, `--d2`, `--ra` in VBlanks. The Python check adds button pulses to
  force predictions to change. The headless executable only adds them when
  given `--pulse`. Each seat uses the window's last-input SOCD policy once per
  live sample. A newer opposing direction wins immediately. Releasing it
  restores the held direction. Simultaneous opposites from rest stay neutral
  until one is released. Plain recordings retain their resolved inputs.
  Retries, corrections and previews never advance the cleaner.
- Gekko stores local frame handles. A rewind resolves VRAM references against
  each step's end-of-step RAM before restoring raw bytes. The same check
  guards hints left behind by discarded timelines. Runahead uses one separate
  before-image and unwinds before the network pump resumes. A confirmed
  history boundary invalidates older handles. The local loopback diagnostic checks
  this boundary on exit. Direct IP sessions also check loading transitions.

## Rollback storage and first-step reuse

RAM writes save each 256-byte block once per tracked step. Repeated inline
stores within that block bypass the recorder. A store that crosses a block
boundary checks both blocks. History retains changed 64-byte chunks and
shares equal 16 KiB device pages across adjacent steps. Default AW checkpoints
omit the inactive [console memory banks](runtime-memory.md#atomiswave-console-memory).

On a paired rollback load and advance, the driver can keep the first step's
result if Maple has not read the changed pad since its input latch. Both
seats must use only directions and A/B/C. The driver checks both stored
latches, copies only the affected device pages, keeps the pending audio
packet and issues a fresh history handle. A six-VBlank correction can then
require only five guest steps.

Loading, speculative previews, coin/start, system buttons, extra buttons,
opposed directions or a failed latch check force normal replay. A window
also requires replay if that step submitted a draw. This avoids keeping
another VRAM image for every such step. Set `DREAM_NETPLAY_DISABLE_REUSE=1`
to force replay for comparison. The session summary reports `reused`.

## Direct IP sessions

Use two copies of the same executable, configuration and prepared data.
From the repository root, substitute the other PC's address on each side.
The host plays 1P, the guest plays 2P. Both must pass `--ready` and
agree on the start step, duration and pacing. Each process binds two UDP
ports. With the default base of 39061 the host uses 39061 and 39063 and the
guest uses 39062 and 39064. Use the same `--port` base on both machines.

```powershell
# Host
.\build-net\game\mslug6_lan.exe --host 192.168.1.11 --ready --difficulty 4 --d1 2 --ra 1 --realtime
# Guest
.\build-net\game\mslug6_lan.exe --join 192.168.1.10 --ready --d2 2 --ra 1 --realtime
```

- Use a trusted LAN. The protocol sends plain UDP with session identifiers,
  checksums and retries for control messages. It provides no encryption or
  peer authentication. Each peer supplies its own cartridge data.
- The default session uses an erased flash and empty SRAM. To share a board,
  the host can explicitly pass `--nvram PATH`. This sends the contents of
  `PATH` and `PATH.sram.bin` (128 KiB each), which may include names and
  scores. Only the host opens the files. The guest ignores its own path.
  Both use a temporary board with no save destination. The host supplies
  the starting RTC and difficulty. `--fixed-clock` selects a repeatable
  seed for comparisons.
- Both peers cold boot locally. By default they compare the full state before
  VBlank 1600, then run 1800 network steps in the console driver. Override
  these values with `--start` and `--steps`. Use `--realtime` to pace by the
  guest scan clock with Gekko time sync. Without pacing the diagnostic runs
  as fast as the link and both CPUs permit.
- The game adapter observes load calls only in the LAN translation. A
  prediction can introduce a false trigger or miss a real one. Both sides
  first agree on the confirmed trigger and the furthest simulated step.
  The lagging peer catches up with confirmed input. The other drains its
  pending corrections. Entry and exit compare the same step, full state,
  input history, TA commands and guest PCM. Prediction and RA stay disabled
  during the synchronized load. The title keeps prediction disabled until
  the next non-title load finishes. A mismatch stops the session.
- `--lag-ms` delays the local outgoing Gekko packets. `--load-wait-ms`
  holds this peer at each load exit while still servicing network traffic.
  These options do not alter the emulated clock.

## DX11 and audio trial

Use the SDL3 development package from the regular Windows setup. Set
`SDL3_DIR` to its CMake package directory. This build keeps the console
entry point so errors and statistics remain visible.

```powershell
cmake -S . -B build-netwin -G Ninja -DCMAKE_BUILD_TYPE=Release -DDREAM_NETPLAY=ON -DDREAM_RENDERER=ON -DDREAM_DX11=ON -DDREAM_WIN32_GUI=OFF -DCMAKE_DEPENDS_USE_COMPILER=OFF "-DSDL3_DIR=$env:SDL3_DIR"
cmake --build build-netwin --target mslug6_lan
.\build-netwin\game\mslug6_lan.exe --host 192.168.1.11 --ready --window
.\build-netwin\game\mslug6_lan.exe --join 192.168.1.10 --ready --window --volume 45
```

`--window` enables DX11, SDL3 playback and real-time pacing. It defaults
to a one-million-step limit. Both peers use their local **P1** keyboard,
controller and combo bindings from the same `config.toml` as offline play.
The host controls seat 1 and the guest controls seat 2. With the default
P1 keyboard profile, use WASD, J/K/L/U/I/O, 5 for coin and 1 for start.
F11 or Alt+Enter toggles fullscreen and Esc leaves the match. Local P2,
Service, Test, pause, quick saves and the Tab menu are inactive in a match.
`--audio` runs the same playback without opening a window.
`--volume` changes only local playback (0–100). Without either switch the
executable also supports the headless checks.

During a match the window title shows `Metal Slug 6 - 24RTT-2J 2D 1RA 0RB`.
RTT and jitter are GekkoNet averages in milliseconds. D is the local input
delay, RA is the active runahead (zero during synchronized loading), and RB
is the latest rollback depth. All three use VBlanks. The title samples twice
per second. RB clears after two seconds without a new correction. RTT and J
show question marks after 1.5 seconds without peer traffic.

The LAN executable shares the offline window, input mapper, video queue
and DX11 renderer. Local crop and stretch preferences apply. The filter
stays on Original to keep local sprite tagging out of synchronized state.
The SDL event thread polls independently of rendering and simulation. It
latches short digital presses until the next input sample and clears pending
presses on focus loss or controller removal. The session resolves opposing
directions once per new local input. Room UI and additional backends remain
pending.

Audio uses an independent AICA mixer. The guest records slot and mixer
writes at sample offsets and shares unchanged 16 KiB pages of wave memory
between pending packets. The recorder checks only pages touched by the
current step or rolled back since the last sample. Discarded previews
never publish a packet. A full restore invalidates the page cache.
A replay replaces its pending packet. Only confirmation
releases the packet for playback. The local mixer continues active channels
through waits at 44.1 kHz. Wave memory is sampled at VBlank boundaries.
Long waits can exhaust the audio streamed by the guest. This path does not
decode future ADX data independently. Check looping sounds, track changes
and long waits by ear on real hardware.

## Local two-process checks

```powershell
python -B framework/netplay/tests/lan.py build-net/game/mslug6_lan.exe --lag-ms 0 --ra 0
python -B framework/netplay/tests/lan.py build-net/game/mslug6_lan.exe --lag-ms 24 --ra 2
python -B framework/netplay/tests/lan.py build-netwin/game/mslug6_lan.exe --window --wait-ms 850 --lag-ms 43
```

Pass the same `--replay-input FILE` to each check to exercise credit, start
and stage loading. The script creates different temporary boards and checks
contents and modification times. It uses 127.0.0.1 and a fixed RTC. The
window check uses hidden windows and SDL's dummy audio driver. It compares
confirmed sound write counts and checks for queue underruns and drops.
It cannot assess audible quality. Compare full state only within the same
build. The window build includes sprite metadata in its checkpoints.

## What the prototype established

The experiment used separate x64 processes, DX11, SDL3 audio and the modified
GekkoNet driver. The host plays 1P and the guest plays 2P. Both can ready up
and leave. The host supplies the initial board clock and NVRAM. Loading,
prediction, runahead and confirmed audio were exercised together.

| Run | Observed result |
| --- | --- |
| First mission, D2 RA1, local UDP | 3,332 matching confirmed steps, 7 checkpoints and 424 sound events. No audio underruns. |
| First mission, D2 RA1, simulated network impairment | 3,331 matching confirmed steps. The two peers rolled back 143 and 298 times, reaching depth 3. No audio underruns. |
| Guest ready at difficulty 4, host changes to 8 | The guest displayed 8 and had to ready again. Both game records and live values were 8 in battle. All 2,931 shared confirmed steps matched. |

The impairment run used 35 ± 8 ms one-way delay, 2% loss, 1% duplication and
occasional reordering. These are local two-process measurements from separate
prototype runs. They do not establish full-route coverage, performance across
PCs or compatibility with other renderers.

## Room contract

Keep the existing **60 Hz units** in the room, protocol, logs and simulation.
One step is one emulated VBlank, about 16.7 ms, even when the game reuses the
previous picture. Preserve the game's normal two-VBlank battle cadence.

| Control | Default | Range | Owner |
| --- | --- | --- | --- |
| Input delay D | 2 | 0–8 | Each peer chooses its own before connecting |
| Visual runahead RA | 1 | 0–3 | Each peer requests a value before connecting |
| Maximum rollback RB | 6 | Fixed | Both peers must agree |
| Difficulty | 4 | 1–8 | Host only, after creating the room and before readying |

Use the minimum of both D values and both RA requests as the common RA.
For example, D3 RA3 against D2 RA1 gives both players RA1. Each keeps their
own D. While runahead is active, estimate extra visual delay as
`(local D − common RA) × 16.7 ms`. This excludes game response, network stalls
and display latency. RA leaves the input schedule and the six rollback slots
intact. Sound follows confirmed events.

1. **Connect.** Check the protocol, build, board data and RB. The prototype
   checks the executable itself. Keep this strict for the first build. Add a
   comparison of simulation-affecting settings before accepting Ready.
2. **Review.** Show both delays, effective RA, peer address and difficulty.
   Only the host has an editable difficulty control. A change increments a
   revision and clears the guest's ready state. Ignore stale Ready messages,
   including ones sent before a change back to the same value. The host's
   Ready locks the setting. Both peers must confirm the same revision.
3. **Start.** Only after both are ready, transfer the host's RTC seed and a
   session copy of Flash and SRAM (128 KiB each). Verify length and checksums
   before cold boot. Warn that the board copy can contain names and scores.
   Do not transmit cartridge data, personal config or quick saves.
4. **Boot.** Disable periodic host-clock synchronization on both machines.
   Apply difficulty to the game's in-memory settings after they load. The
   game adapter translates 1–8 to 0–7. Preserve the setting for a later 2P
   join or continue. Give the LAN board no writable personal NVRAM path.
5. **Leave.** On normal exit, notify the peer and bound the wait for its
   reply. On disconnect, abandon speculative output and return to the last
   confirmed state where possible. Discard the session board on every exit,
   including initialization failure. Restore the user's local settings.

## Where the code belongs

The following boundaries are proposed. Keep game addresses, loading callers,
audio resource identifiers and difficulty encoding out of the AW driver.

| Area | Responsibility |
| --- | --- |
| `third_party/` and CMake | Pin the tested GekkoNet revision and the required driver and UDP adapter sources. Record provenance and licenses. Remove developer paths and prebuilt probe objects. |
| `framework/netplay/` | Room state, ordered control traffic, input transport, peer timing, confirmed steps, rollback history, runahead and load barriers. |
| [Boot](../framework/boot/) and [AW](../framework/aw/) | Select offline or LAN execution, construct an isolated board, own the clock and release session resources. |
| [Runtime](../framework/runtime/) | Track writes and restore guest memory and devices. Keep the existing [quick-save format](save-state.md) independent of rollback history. |
| [Input](../framework/input/) and [rendering](../framework/render/) | Reuse local mappings, controller assignment, the window thread, UI and backend selection. Publish a complete frame chosen by the session. |
| [Audio](../framework/audio/) | Own local output, device fallback, gain controls and shutdown. Share AICA mixer code across offline emulation and confirmed playback. |
| `game/netplay/` and [translation hooks](../game/hooks/) | Identify MS6 loads, resource transfers, sound starts and stops, and apply the room difficulty. Generate checked hooks during the normal translation pass. |

**Open decision — process lifetime.** The preferred first design is one
executable with a separate LAN process launched from the Tab menu. A proposed
`--lan` entry would own the room and the whole match. The offline instance
would suspend input and release audio while the child runs. Define the handoff
for pending saves, controllers, audio and window focus before choosing this
over an in-process restart. Either design must support returning to the lobby
and starting a second match without stale state.

## Simulation and output rules

### One owner for input and timing

Use the existing local mappings and direction cleaning, then sample once per
new input step. Map the local player to the assigned seat, including the
separate 2P coin signal. Retries reuse the same sample. Replays and runahead
use driver inputs and never poll the keyboard or pad again.

The online driver owns pacing and peer time adjustment. Bypass the independent
window pacer and local RTC refresh in LAN mode. Check the input latch against
the existing Maple sequence. A one-step shift can change which battle update
sees a short press.

### Rollback, runahead and loading

- Keep six undo deltas and seven device states. Back up a 256-byte block on
  its first write, then retain changed 64-byte pieces. Cover CPU fast paths,
  DMA, store queues, native copies and ARM7 writes. Verify restoration against
  full RAM, VRAM, audio RAM and device snapshots in tests.
- The prototype can refer to a block in **end-of-step RAM** when its bytes
  match the old VRAM block exactly. Store the old bytes on a mismatch.
  Undo steps newest first. Within each step, resolve the VRAM references
  **before** undoing any RAM writes. Reversing this order can copy the wrong
  texture. Test a source that changes during the same step and compare the
  restored banks byte for byte. Keep audio RAM deltas in the first version.
  The separate experimental audio resource index is optional.
- Give the entire RA sequence a temporary before-image. Restore it before
  further real execution. Only the final usable picture may reach presentation.
  Keep the last real picture if a preview encounters a load.
- When a real load begins, wait for confirmation, drain speculative work,
  suspend RA and set prediction to zero. At the entry and exit compare the
  step, memory banks, devices, board data and accumulated draw and audio
  checksums. During the load, advance in lockstep. Commit a new history
  boundary on exit, reset pacing and restore the appropriate prediction
  policy. The prototype keeps prediction at zero after a title-screen load
  until a subsequent non-title load finishes.
- Treat mismatch or timeout as a session error. Report the first differing
  step and subsystem when known, then return safely. Automatic state repair
  and reconnection are outside the first milestone.

### Presentation and audio

The first draw captures 8 MiB of VRAM. Each later draw shares unchanged
4 KiB pages with the preceding snapshot. Every machine tracks its own dirty
pages. Undoing a preview or rewinding a step marks the restored ranges,
including VRAM blocks restored from RAM references. Loading a full checkpoint
invalidates all pages. This cache serves presentation only. The six-step
rollback history still stores its own deltas.

The simulation stages real and runahead draws separately. A load blocks
the preview. Corrected inputs can replace a previously shown preview even
when Gekko sends no rollback event. Each draw keeps its registers, palette,
cycle count, background patch data and page references. The renderer presents
the selected GPU target directly and drops older queued pictures under load.
It changes the scan-out address only in the private copy of the registers.

Keep guest AICA state in rollback. Send confirmed sound events once to local
playback. Existing music and eligible voices can continue during a network
wait. New tracks, stops and channel replacement follow confirmed game events.
Discard speculative events on rewind. Keep playback at 1.0× and apply personal
gains on the local output side, outside the synchronized PCM checksum.

## Proposed controls during a match

| Policy | Controls |
| --- | --- |
| Local only | Keyboard and gamepad bindings, combinations, UI language, fullscreen, filters, scaling and the four volume controls |
| Inherit from the host's board copy | Lives, time, continue, violence, Free Play and other saved arcade settings, with the room override for difficulty |
| Agree before boot and lock | Maximum brightness, overscan removal and the Mission 2 sky fix. Start with draw timing optimization, loading optimization and map resource preload enabled on both ends. |
| Disable during play | Cheats, debug and service controls, TEST, quick saves and loads, pause, reset, unlimited speed and renderer changes that restart the board |

Enforce restrictions in both menu actions and hotkeys. Opening Tab should
release local gameplay input while the session keeps running. A visual patch
that changes guest memory or draw commands must remain synchronized. A backend
or filter can remain local only if it leaves guest-visible state unchanged.

## Integration milestones and acceptance

1. **Reproducible build.** Build the x64 LAN target from a clean checkout
   and independently prepared game data. Remove dependencies on external
   worktrees, generated probe files and archived objects. Keep the existing
   offline Windows x64, x86 and Linux configurations building.
2. **Deterministic execution.** Run two headless peers with different personal
   NVRAM, settings and clocks. Compare confirmed inputs, devices, memory,
   draw commands and PCM with a no-loss baseline. Exercise six-step recovery,
   RA0–RA3, asymmetric D and a refused version or settings mismatch. Measure
   CPU time, peak memory and offline overhead with tracking disabled.
3. **Window and sound.** Compare the same first-mission inputs with the
   prototype. Test late 2P join, short presses, controller reconnect, heavy
   explosions, looping sounds, track changes and long waits. Check for repeated
   events, audio underruns and stale textures. Start with DX11, then test the
   other supported backends and mixed-backend pairs.
4. **Room and menus.** Test guest read-only difficulty, revision changes
   during Ready, cancellation before NVRAM transfer, independent local
   volume and video settings, blocked shortcuts and two consecutive matches.
   Replace prototype process exits and assertions on recoverable errors with
   orderly cleanup.
5. **Two-PC validation.** Play through missions 1–5, branches, bosses, endings,
   ranking and return to title. Include unequal load times, jitter, lost and
   reordered packets, disconnects in play and loading, and an audio device
   failure. Verify matching checkpoints, no prediction during loading and
   unchanged personal save contents and modification times after exit.

Start with Windows x64. The prototype uses Windows fibers and x64 SSE4.2 CRC
instructions. Check CPU support before enabling that path. Validate the
project's [Windows compatibility targets](build-windows-compat.md) separately
and keep x86 offline until the CRC path and cross-build determinism are tested.
