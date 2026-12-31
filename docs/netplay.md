# P2P netplay

See [direct IP diagnostics](netplay-diagnostics.md) for waiting, timeouts, local failure traces and offline replay.

Both Windows packages start in single-player mode. An x86 host can play with an x64 guest and vice versa. Open **Tab → P2P Play** in `mslug6_boot.exe` to [host or join a match](#play-from-the-lobby)
in the same window. The game uses the [pinned GekkoNet sources](../third_party/GekkoNet/UPSTREAM.txt)
and direct IPv4 UDP. Each player keeps the renderer active in their own window.
Both packages support Direct3D 11, Direct3D 9Ex and OpenGL. The x64 package
also supports Vulkan and the x86 package includes traditional Direct3D 9.

## Port registration

[The game adapter](../game/netplay/load.cpp) registers the two host controls in
protocol 2 order. Difficulty uses the first value (1–8, default 4) and Blood &
Violence uses the second (default on). The game owns the translation keys,
patch list, rule application and guest memory checks. The adapter requests
448-line cropping and a synchronized start at VBlank 1600. Local verification
defaults to VBlank 2400 and the loopback test script selects VBlank 3200.
An explicit `--start` overrides these defaults. Keep the two wire
positions stable when updating the framework. The [game-specific log checks](../game/tests/netplay_log.py)
exercise the live board settings in the paired test.

The adapter marks the title load with `Load::BeginNoPrediction`. Remote input
prediction stays off after that load until the next normal load ends. Local
runahead resumes at each load exit. These markers keep the protocol 2 values.

## Build the game with P2P play

The [x64 Windows build](../README.md#windows), [x86 XP build](build-windows-compat.md#build-the-x86-launcher),
[MinGW DLL packages](framework-aot.md#build-a-dll-package) and DX11-only builds
enable `DREAM_NETPLAY` by default in fresh build directories. Use
`-DDREAM_NETPLAY=ON` for an older cache or `-DDREAM_NETPLAY=OFF` for offline play.
Headless tests require explicit opt-in.
Use a separate build directory and matching SDL3 DLL for each architecture.
Local F7/F8 save states remain specific to their architecture. Peers exchange
inputs and checksums and rebuild their own state. The replay cursor uses a
fixed 64-bit field in netplay checkpoints on both builds.

For the DX11-only example below, use an x64 Developer PowerShell for Visual Studio with MSVC, CMake, Ninja,
Python 3.11 or newer and the Windows SDK's `fxc`. Prepare your own legally
dumped game data with the [local preparation steps](../README.md). Set
`SDL3_ROOT` to the SDL3 development package directory. From the repository
root, use a separate build directory for the translation with netplay hooks
and guest write tracking. The game supports `DREAM_WIN32_GUI=ON`.
The separate `mslug6_lan` diagnostic driver keeps its console.

```powershell
cmake -S . -B build-netwin -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DDREAM_RENDERER=ON -DDREAM_DX11=ON -DDREAM_WIN32_GUI=ON `
  -DDREAM_NETPLAY=ON -DDREAM_EXTRA_FILTERS=ON `
  -DCMAKE_DEPENDS_USE_COMPILER=OFF "-DSDL3_DIR=$env:SDL3_ROOT/cmake"
cmake --build build-netwin --target mslug6_boot
.\build-netwin\game\mslug6_boot.exe --config game/game.toml --window
```

For diagnostics, `mslug6_boot.exe --lobby` opens the lobby directly.
The optional `mslug6_lan` target shares the translated game code and
supports scripted tests. Its window build opens the lobby with no arguments.
Use `--lobby` as the first argument when supplying a custom `--port` or
`--config`. Exiting a directly launched lobby closes the program.

```powershell
cmake --build build-netwin --target mslug6_lan
.\build-netwin\game\mslug6_lan.exe --lobby --config game/game.toml
```

## Build and check the headless core

The headless configuration builds the `mslug6_lan` driver without a
window or an interactive lobby.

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
(default start 2400).

At VBlank Out, the input latch requests a return to the outer SH-4 dispatcher.
The CPU finishes any active device callback, then yields at an interrupt
transfer or the next translated poll. It never advances the guest clock to
reach a pause point. A second latch before dispatch still stops the session.

During rollback play, the dispatcher enters exception handlers directly.
Snapshots include the interrupted PCs and stack pointers so a restored RTE
can distinguish a normal return from a guest task switch. Local save files
keep their existing layout. The translator builds a sparse index for unique
resume labels hidden by overlapping functions. Exact entries and matching
overlays keep priority. Games do not register pause addresses.

- `--verify` checks groups of up to six VBlanks. It injects incorrect 2P
  inputs, undoes those steps and compares the complete initial snapshot.
  Replaying the resolved inputs without tracking must reproduce every TA
  and PCM result and the full final snapshot. `retained_bytes` counts the
  retained device-page payload and delta capacities. Scratch buffers, source
  hints, verification snapshots and process overhead are excluded.
- The Python check starts a reference and two local peers on 127.0.0.1.
  It selects a free pair of consecutive UDP ports for `--loopback 1` and
  `--loopback 2` and passes the same `--port BASE` to both. It checks final
  confirmation, inputs, TA commands, PCM and full state against the reference.
  Its default test adds 24 ms of one-way delay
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
seats may use directions, buttons 1–6 and Start. The driver checks both stored
latches, copies only the affected device pages, keeps the pending audio
packet and issues a fresh history handle. A six-VBlank correction can then
require only five guest steps.

Loading, speculative previews, coin (including the recording alias), system buttons,
opposed directions or a failed latch check force normal replay. A window
also requires replay if that step submitted a draw. This avoids keeping
another VRAM image for every such step. Set `DREAM_NETPLAY_DISABLE_REUSE=1`
to force replay for comparison. The session summary reports `reused`.

## Play from the lobby

Each player needs a matching release and local cartridge dump. Install paths,
TOML formatting, renderer choices and personal controls and volume can differ.
Use window builds on both PCs. Check [compatibility](#compatibility-checks) before connecting.

1. Open **Tab → P2P Play**. The game pauses and keeps the current
   single-player picture visible behind the lobby.
2. The host (1P) selects **Create Room**. The room shows the actual host
   UDP port and hides both IP addresses. Share the host's reachable IPv4
   address and port with the guest separately.
3. The guest (2P) selects **Join Room**, enters or pastes `IPv4[:port]` and
   presses Enter. For the default port **10086**, `192.168.1.10` is enough.
   If the room shows another port, include it, for example `192.168.1.10:52014`.
   The address editor accepts ports 1024–65535.
4. The host sets **Input Delay (D)**, **Run-Ahead (RA)**, **Difficulty**
   and **Blood & Violence** for both players. The guest sees the same values
   and can only review them. Changing any setting clears the guest's ready
   status. When both players select **Ready** for the same rules, the match
   starts automatically. Only then does the single-player run end.
5. During play, **Tab** opens local controls. Select **Leave Match** or
   press **Esc** with the menu closed to return to the lobby.

**Esc** backs out one page at a time. On the main lobby page, what happens
depends on whether a match has started since you opened the lobby.

| When you leave the main lobby | Action | Result |
| --- | --- | --- |
| Before starting a match | **Esc** or **Return to Game** | Continue the same single-player run. A game that was already paused stays paused. |
| After a match | **Esc** or **Return to Single Player** | Restart single-player mode from a cold boot with your local NVRAM. |

Neither transition creates or restores a quick save. Closing the window
exits the application.

Each player starts every match with a fresh temporary board. Flash is erased
to `0xff` and SRAM starts at zero. The game initializes its factory settings,
then applies OTHER, English, both the credit counter and difficulty display,
and the host's difficulty and blood settings. Neither player's personal NVRAM
is loaded, transmitted or overwritten by the match.

### Network requirements

The host tries UDP **10086** by default. If the requested port is busy,
the host binds port 0 so Windows assigns an available port. The guest
always uses a temporary local port. Each player keeps one UDP socket from
the lobby through the match. Room control messages, board synchronization
and GekkoNet input packets all use that socket.

**Round trip (RTT)** shows the latest time in milliseconds for a lobby
probe to reach the other peer and its reply to return. Each side sends
its own probe every 500 ms while connected. Packet arrival wakes the lobby
early. The two readings can differ because they include scheduling and
rendering time on both machines. The display shows `-- ms` until the first valid response and after
1.5 seconds without a fresh one. RTT never changes D, RA or readiness.

For Internet play the guest must be able to reach the host's UDP endpoint.
Check firewall and router settings for the actual port. When using port
forwarding, give the guest the public address and external port. There is
no automatic NAT hole punching or relay. Use trusted peers. The protocol
uses session identifiers, checksums and control retries over plain UDP
without encryption or peer authentication.

## Compatibility checks

This version uses **protocol 2, simulation core 4, SH-4 math revision 1 and timing revision 1**.
Update both peers together. The protocol works across x86 and x64 without exchanging
local save states. Keep the same interpreter mode and game translation on both
peers. With [external AOT](framework-aot.md#replace-an-external-core) use
the corresponding core update for each CPU architecture. A successful
handshake cannot prove that two different translations behave identically.

The mode word carries the [SH-4 math revision](emitter-design.md#fpu-wp13)
in bits 31–16, the [timing revision](emitter-design.md#sh-4-issue-timing-and-interrupt-checks-adr-7)
in bits 15–8 and flags in bits 7–0. Peers and traces from builds without the
timing field have revision zero. A mismatch stops negotiation or trace
verification before simulation. External AOT cores must also match the local
framework's math and timing revisions before joining a session.

The lobby and direct IP sessions use the same compatibility record. The
handshake compares protocol, simulation core, math, timing, game and rules revisions,
renderer/interpreter modes, translated program CRC32, cartridge identity
and the ordered list of enabled session patches. Cartridge identity covers
the game ID, entry and load/link addresses, region, payload layout, board
key and each chip's offset, size and expected CRC. Local paths, comments,
build timestamps and executable bytes do not enter the record.

CMake records the CRC32 of the translation input when configuring the game.
At session startup each peer checks the local program and cartridge chips
against its build, without writing to personal board files. The cold-boot
state comparison remains mandatory. These checks detect accidental
incompatibilities. They do not authenticate either peer.

When making incompatible changes, increment the relevant revision on the
first build that requires the change.

| Revision | When to increment |
| --- | --- |
| `Compatibility::protocol` | UDP messages or GekkoNet wire behavior changes |
| `Compatibility::core` | CPU, device, timing or checkpoint semantics change |
| [`sh4::fp::kMathVersion`](../framework/runtime/include/dream/runtime/sh4/math/version.h) | Guest-visible floating-point results change |
| `game_revision` in `game/netplay/load.cpp` | Game translation or native overrides change simulation behavior |
| `rules_revision` in the same file | Board defaults, room rules or patch behavior change without changing patch names |

## Scripted direct IP sessions

Use compatible builds and matching prepared game data.
From the repository root, substitute the other PC's address on each side.
The host plays 1P, the guest plays 2P. Both must pass `--ready` and
agree on the start step, duration and pacing. These commands bypass the
lobby and use fixed UDP ports. The host binds `base` (default 10086) and
the guest binds `base + 1` (default 10087). To change the pair, pass the
same `--port BASE` (1024–65534) on both machines. Each process uses a single socket.

```powershell
# Host
.\build-net\game\mslug6_lan.exe --host 192.168.1.11 --ready --difficulty 4 --d1 2 --ra 1 --realtime
# Guest
.\build-net\game\mslug6_lan.exe --join 192.168.1.10 --ready --d2 2 --ra 1 --realtime
```

- Scripted diagnostics retain per-player timing. The host sets `--d1`,
  the guest sets `--d2`, and each can request `--ra`. Both keep their own
  delay. The effective RA is the minimum of both delays and both RA
  requests. For example, D3 RA3 against D2 RA1 gives both players RA1.
- Scripted sessions use the same fresh board policy as the lobby. The
  former `--nvram` option is rejected. The host supplies
  the starting RTC, `--difficulty 1..8` and `--blood 0|1`. The guest cannot
  override those rules. `--fixed-clock` selects a repeatable seed for comparisons.
- Both peers cold boot locally. By default they compare the full state before
  VBlank 1600, then run 1800 network steps in the console driver. Override
  these values with `--start` and `--steps`. Use `--realtime` to pace by the
  guest scan clock with Gekko time sync. Without pacing the diagnostic runs
  as fast as the link and both CPUs permit.
- The netplay translation lets the game adapter observe load calls. A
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

## Window and audio diagnostics

For scripted window tests, build the [diagnostic executable](#build-the-game-with-p2p-play)
and start one command on each PC.

```powershell
.\build-netwin\game\mslug6_lan.exe --host 192.168.1.11 --ready --window
.\build-netwin\game\mslug6_lan.exe --join 192.168.1.10 --ready --window --volume 45
```

`--window` enables the local renderer, SDL3 playback and real-time pacing. It defaults
to a one-million-step limit. Both peers use their local **P1** keyboard,
controller and combo bindings from the same `config.toml` as offline play.
The host controls seat 1 and the guest controls seat 2. With the default
P1 keyboard profile, use WASD, J/K/L/U/I/O, 5 for coin and 1 for start.
F11 or Alt+Enter toggles fullscreen and Esc leaves the match. Local P2,
Service, Test, pause and quick saves are inactive in a match. Tab opens
the local menu while simulation continues on both peers.
`--audio` runs the same playback without opening a window.
`--volume` changes only local playback (0–100). Without either switch the
executable also supports the headless checks.

During a match the window title shows `Metal Slug 6 - 24RTT-2J 2D 1RA 0RB`.
RTT and jitter are GekkoNet averages in milliseconds. D is the local input
delay, RA is the active runahead (zero during synchronized loading), and RB
is the latest rollback depth. All three use VBlanks. The title samples twice
per second. RB clears after two seconds without a new correction. RTT and J
show question marks after 1.5 seconds without peer traffic.

Both entry points share the offline input mapper, video queue and renderer
selection. Cropping starts at 640×448. Stretch follows the local profile.
The filter stays on Original to keep local sprite tagging out of synchronized state.
Direct3D 11 and Vulkan present on a dedicated thread. Direct3D 9Ex and
OpenGL draw on the SDL window thread, which polls events while waiting for
new frames. Simulation runs independently in both cases. Offline play can sample the
controller again at a Maple read. Online play fixes one controller sample
per new VBlank for both peers. Coin switches advance at the VBlank boundary.
Presses released between samples are ignored, including during network waits.
The session resolves opposing directions once and reuses the result on retries
of the same frame. Rollback uses the recorded frame inputs. Menu navigation
and window shortcuts still handle key events.

After the initial snapshot, core 4 advances guest AICA channel state but
skips output mixing and DSP processing on the simulation thread. This applies
to forward play, replay and runahead on headless and windowed peers.
The guest PCM digest then covers silent samples, so compare actual playback
separately when checking audible differences. Offline play still mixes
the guest audio directly.

Match audio uses an independent AICA mixer. The guest records slot and mixer
writes at sample offsets and shares unchanged 16 KiB pages of wave memory
between pending packets. The recorder checks only pages touched by the
current step or rolled back since the last sample. Discarded previews
never publish a packet. A full restore invalidates the page cache.
A replay replaces its pending packet. Only confirmation releases the packet
for playback. The mixer applies register writes at their recorded sample
offsets. It installs the end-of-step wave pages **after** mixing the packet.
Installing them first can expose the next pass of an ADX ring buffer while
the current pass is still playing.

If the device queue runs low during a wait, the local mixer continues active
channels at 44.1 kHz. It saves its position once per wait and tracks writes
to the local DSP delay memory in 256-byte blocks. When confirmed audio
returns, the mixer restores its registers, channels and DSP state and blends
the outgoing sound into the first 192 confirmed samples (about 4.35 ms).
Samples played during a wait never advance the confirmed playback cursor.
Long waits can exhaust the audio streamed by the guest. This path does not
decode future ADX data independently. Check looping sounds, track changes
and long waits by ear on real hardware.

## Local two-process checks

```powershell
python -B framework/netplay/tests/lan.py build-net/game/mslug6_lan.exe --lag-ms 0 --ra 0
python -B framework/netplay/tests/lan.py build-net/game/mslug6_lan.exe --lag-ms 24 --ra 2
python -B framework/netplay/tests/lan.py build-netwin/game/mslug6_lan.exe --window --wait-ms 850 --lag-ms 43 --difficulty 8 --blood 0
python -B framework/netplay/tests/lan.py build-a/game/mslug6_lan.exe --guest-executable build-b/game/mslug6_lan.exe --window --pulse --lag-ms 43 --require-rollback
```

For a four-renderer build, select the host and guest renderers independently.
The test checks the active backend on each peer and fails on a fallback.
Valid keys are `dx11`, `vulkan`, `dx9`, `dx9classic` and `opengl`. If `--guest-backend` is
omitted, `--backend` applies to both.

```powershell
python -B framework/netplay/tests/lan.py build-win/game/mslug6_lan.exe --window --backend vulkan --guest-backend opengl --start 3200 --steps 360 --pulse --lag-ms 43 --jitter-ms 6 --net-seed 42 --require-rollback
```

Pass the same `--replay-input FILE` to each check to exercise credit, start
and stage loading. The script gives each player different local Flash and
SRAM files and checks that their contents and modification times stay
unchanged. It checks the live region, language, HUD flags and host rules
on both peers. It uses 127.0.0.1 and a fixed RTC. The
window check uses hidden windows and SDL's dummy audio driver. It compares
confirmed sound write counts and checks for queue underruns and drops.
It cannot assess audible quality. Use `--guest-executable` to test an
independent build with a different local path and TOML layout. Add
`--require-rollback` to require prediction corrections on both peers.
Window builds include sprite metadata in their checkpoints, so both peers
must use the same build mode.

### Cross-architecture rollback timing

Build `mslug6_lan` in both directories. Start the x86 host with an x64 guest
as shown below. Omit `--guest-executable` for two x86 peers or swap the paths
to reverse the roles. Add `--replay-input FILE` for a recorded scene.

```powershell
python -B framework/netplay/tests/lan.py build-xp/game/mslug6_lan.exe `
  --guest-executable build-win/game/mslug6_lan.exe --window --backend dx11 `
  --start 3200 --steps 1200 --pulse --lag-ms 107 --jitter-ms 2 --net-seed 42 `
  --require-rollback --profile-rollback
```

The optional profiler measures each local correction from loading the old
state through saving the last replayed step, including device snapshots and
memory deltas. It excludes waiting for packets, the next forward step, local
runahead and presentation. The six-VBlank report groups full replays and
first-step reuse separately. `over_budget` counts corrections longer than
one 60 Hz interval. Actual depth depends on input changes and packet timing.

## What the prototype established

The experiment used separate x64 processes, DX11, SDL3 audio and the modified
GekkoNet driver. The host plays 1P and the guest plays 2P. Both can ready up
and leave. That prototype sent the host's initial board clock and NVRAM. Loading,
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
| Input delay D | 2 | 0–8 | Host sets one delay for both players |
| Visual runahead RA | 1 | 0–3, at most D | Host sets one value for both players |
| Maximum rollback RB | 6 | Fixed | Both peers must agree |
| Difficulty | 4 | 1–8 | Host only, after creating the room and before readying |
| Blood | On | On or off | Host only, with the same readiness rules as difficulty |

In an interactive room, lowering D below RA also lowers RA to the new D.
For example, changing D3 RA2 to D1 gives both players D1 RA1. The guest's
local defaults do not affect the room. While runahead is active, estimate
extra visual delay as `(D − RA) × 16.7 ms`. This excludes game response,
network stalls and display latency. RA leaves the input schedule and the
six rollback slots intact. Sound follows confirmed events.

1. **Connect.** Compare the compatibility record, pacing and RB.
   The initial state comparison after cold boot also checks
   the result of preparing the board locally.
2. **Review.** Show the host port, RTT, seats, readiness and room rules.
   The address appears only in the guest's join editor. Each host edit to
   D, RA, difficulty or blood advances the revision and cancels the guest's
   readiness, even when the host changes a value back. Selecting **Ready**
   locks the host's controls until the host cancels.
3. **Start.** Both peers must confirm the same revision. The handshake
   checks all four settings against the accepted rules and transfers the
   host's RTC seed. Each peer creates its own temporary board with erased
   Flash and zeroed SRAM. Cartridge data, NVRAM, personal config and quick
   saves stay local.
4. **Boot.** Disable periodic host-clock synchronization on both machines.
   Apply OTHER, English, both HUD counters, difficulty and blood after MS6
   decodes its settings. The adapter translates 1–8 to 0–7 and checks the
   resulting live values. Preserve the settings for a later 2P
   join or continue. Give the session board no writable personal NVRAM path.
5. **Leave.** Notify the peer on normal exit. Discard the session board on
   every exit, including initialization failure. Leaving a match returns
   to the lobby. A disconnect displays an error before returning.

## Where the code belongs

The following boundaries are proposed. Keep game addresses, loading callers,
audio resource identifiers and difficulty encoding out of the AW driver.

| Area | Responsibility |
| --- | --- |
| `third_party/` and CMake | Pin the tested GekkoNet revision and the required driver and UDP adapter sources. Record provenance and licenses. Remove developer paths and prebuilt probe objects. |
| `framework/netplay/` | Room state, ordered control traffic, input transport, peer timing, confirmed steps, rollback history, runahead and load barriers. |
| [Boot](../framework/boot/) and [AW](../framework/aw/) | Select offline or P2P execution, construct an isolated board, own the clock and release session resources. |
| [Runtime](../framework/runtime/) | Track writes and restore guest memory and devices. Keep the existing [quick-save format](save-state.md) independent of rollback history. |
| [Input](../framework/input/) and [rendering](../framework/render/) | Reuse local mappings, controller assignment, the window thread, UI and backend selection. Publish a complete frame chosen by the session. |
| [Audio](../framework/audio/) | Own local output, device fallback, gain controls and shutdown. Share AICA mixer code across offline emulation and confirmed playback. |
| `game/netplay/` and [translation hooks](../game/hooks/) | Identify MS6 loads, resource transfers, sound starts and stops, and apply the room difficulty. Generate checked hooks during the normal translation pass. |

The lobby pauses the offline board and uses the same SDL window and
renderer to display the last frame. Backing out before a match restores the
previous pause state on the same board. Once both players commit to a
match, pending quick-save writes finish and the offline board saves its
NVRAM and shuts down. The match runs on an isolated board. Before the
lobby reopens, the game releases the session board, patches, socket,
audio and renderer. A later return to single-player mode creates a new
offline board from the local profile.

## Simulation and output rules

### One owner for input and timing

Use the existing local mappings and direction cleaning, then sample once per
new input step. Map the local player to the assigned seat, including the
separate 2P coin signal. Retries reuse the same sample. Replays and runahead
use driver inputs and never poll the keyboard or pad again.

The online driver owns pacing and peer time adjustment. Bypass the independent
window pacer and local RTC refresh in P2P mode. Check the input latch against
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
background patch data and page references. The renderer presents
the selected GPU target directly and drops older queued pictures under load.
It changes the scan-out address only in the private copy of the registers.

F10 uses the same counter as offline play. It counts successful window
presentations and measures speed from the guest clock at real VBlanks.
When the game holds a picture, the next VBlank reuses its GPU target
without drawing the scene again. Runahead and intermediate rollback steps
do not advance this clock. During a network wait, Tab can refresh the local
menu without dimming the picture or adding frames to the counter.

Keep guest AICA state in rollback. Send confirmed sound events once to local
playback. Existing music and eligible voices can continue during a network
wait. New tracks, stops and channel replacement follow confirmed game events.
Discard speculative events on rewind. Keep playback at 1.0× and apply personal
gains on the local output side, outside the synchronized PCM checksum.

## Controls during a match

| Policy | Controls |
| --- | --- |
| Local only | P1 bindings and combinations, UI language, fullscreen, crop, stretch, master volume, music, effects and voice |
| Temporary board | Lives, time, continue and Free Play use board defaults unless the host explicitly supplies a command-line test image |
| Room rules | OTHER, English, credits and difficulty visible, host-selected D, RA, difficulty and blood |
| Enabled on both peers | Maximum brightness, Mission 2 sky fix, draw timing optimization, loading optimization and map resource preload |
| Disabled during play | Overscan removal, cheats, debug and service controls, TEST, save/load, pause, reset, unlimited speed, sprite filters and renderer changes |

Tab releases local gameplay input while the session keeps running. Closing
and reopening it preserves edits for this match. All changes are discarded
on exit and leave the offline configuration intact. A visual patch
that changes guest memory or draw commands must remain synchronized. A backend
or filter can remain local only if it leaves guest-visible state unchanged.

## Integration milestones and acceptance

1. **Reproducible build.** Build the x86 and x64 netplay targets from a clean checkout
   and independently prepared game data. Remove dependencies on external
   worktrees, generated probe files and archived objects. Keep the existing
   offline Windows x64, x86 and Linux configurations building.
2. **Deterministic execution.** Run two headless peers with different personal
   NVRAM, settings and clocks. Compare confirmed inputs, devices, memory,
   draw commands and PCM with a no-loss baseline. Exercise six-step recovery,
   RA0–RA3, asymmetric D in scripted tests and rejection of mismatched
   versions or settings. Measure CPU time, peak memory and offline overhead
   with tracking disabled.
3. **Window and sound.** Compare the same first-mission inputs with the
   prototype. Test late 2P join, short presses, controller reconnect, heavy
   explosions, looping sounds, track changes and long waits. Check for repeated
   events, audio underruns and stale textures. Start with DX11, then test the
   other supported backends and mixed-backend pairs.
4. **Room and menus.** Test all four host-only settings, readiness changes,
   RTT expiry and recovery, host port fallback, independent local volume
   and video settings, blocked shortcuts and two consecutive matches.
   Leave the lobby before a match from both an active and a paused game.
   Check the original run and pause state in each case. Verify a fresh
   offline boot after a match and close the window from each mode.
5. **Two-PC validation.** Play through missions 1–5, branches, bosses, endings,
   ranking and return to title. Include unequal load times, jitter, lost and
   reordered packets, disconnects in play and loading, and an audio device
   failure. Verify matching checkpoints, no prediction during loading and
   unchanged personal save contents and modification times during P2P play.
   Exclude the offline board's normal save when starting the first match.

Validate the project's [Windows compatibility targets](build-windows-compat.md)
separately. MinGW x86 resumes SH-4 dispatch on one host stack.
MSVC x86 saves the x87 and SSE state around fiber switches
because [Windows XP lacks the floating-point switch flag](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-createfiberex).
After restoring a checkpoint, execution resumes with the guest FPSCR mode.
Peer checksums use integer operations and require no SSE4.2 CRC instructions.
