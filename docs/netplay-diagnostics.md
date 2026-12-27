# Direct IP match diagnostics

Use the files under `logs/` beside the executable. Take the log and, if present, the `.awtrace` from **each** player. Match files by process ID, time and seat. A guest fault, a confirmed mismatch and a missing peer have different causes. The first failure line records which operation was in progress before the driver tried to discard any predictions.

## What changes during a match

The lobby and game keep the same IPv4 UDP socket. After the Hello exchange a Winsock event thread services that socket, with separate 256-datagram receive and transmit queues. The session thread owns packet validation, GekkoNet, input sampling, rollback, runahead and load barriers. The worker never predicts or acknowledges input. It stops before socket close. The wire format, six-VBlank history and game clock are unchanged.

- During cold boot the session polls the room at the first pre-run VBlank and then at roughly 50 ms intervals of host time. This drains the faster peer's repeated barrier messages. Each side waits for its own initial state hash before acknowledging the barrier. Local replay and the game clock are independent of this polling.
- In normal play the title shows `Waiting for peer` after about three seconds of silence. Fifteen seconds without a peer or without confirmed input ends play. Heartbeats alone cannot keep a stalled simulation alive.
- A confirmed load drains pending predictions and uses synchronized input. The Gekko disconnect timer pauses during the exchange and for five seconds after the load ends. Load control exchanges and progress checks still have their own 30-second limits. A speculative load marker cannot suspend the disconnect timer.
- Real-time pacing uses the latest Gekko time adjustment, capped at 2 ms per eligible step. A 30-tick cooldown runs after a reset. Catch-up and synchronized steps discard stale adjustments. Input is sampled once per new local step, including after a wait.
- A long pause can still exhaust the local audio buffer. Compare the two confirmed guest PCM digests separately from the local playback counters.

## Read the text log

| Field | Interpretation |
| --- | --- |
| `First failure` | Phase, seat, simulation and confirmed frames, attempted step, correction depth, RA, load status, guest PC and VBlank. The boot phase has a shorter record. |
| `last_sample_idle_ms` | Receive silence at the last half-second timing sample. Gekko clears the live reading on disconnect. |
| `Input waits` | Number of failed advances with exhausted prediction, total and longest wait, peak unacknowledged frames and longest sample gap outside loading. Repeated polls during a single wait count once. |
| `UDP` | Per-process packet counts, queue peaks, full transmit queue attempts, receive drops, longest packet gaps and socket errors. Queue pressure alone cannot measure Internet packet loss. |
| `UDP phase` | Local phase at the time of each queue operation. `packets` includes all received datagrams, `peak` counts queued datagrams, and `dropped` counts arrivals discarded by a full receive ring. The five drop counts sum to `rx_dropped`. `input_dropped` counts overflows of the separate queue for validated Gekko packets. |
| `Corrections` | Number and cost of rollback corrections, first-step reuse and corrections above one VBlank. |

Read the five phase rows on each peer separately. `boot` covers pre-run and initial hashing. `sync` covers the first barrier. `play` includes predictions and corrections. `load` starts when the peers align a confirmed load and lasts through its exit barrier. `finish` covers the final barrier and drain. One peer can be in `sync` while the other is still in `boot`.

See [runtime logging](logging.md) for verbosity and crash dump settings. Crash dumps remain off by default.

## Capture and replay

With file logging enabled, a failed match normally writes `logs/netplay-<pid>-<time>-<sequence>.awtrace` before cleanup. Normal completion and voluntary departure do not create automatic traces. The capture starts after negotiation. A failed handshake, an unwritable directory or an abrupt process exit can leave no trace. Set the environment variable `DREAM_NETPLAY_TRACE=0` before launch to disable automatic capture.

**A trace contains both players' game inputs.** It also records compatibility identifiers, clock seed, rules, D and RA, event order, load fences, first-step reuse and output checks. It omits ROM data, machine snapshots, personal NVRAM, raw network packets, addresses and filesystem paths. Files stay local. Share only with trusted recipients and delete them when finished. Text log rotation does not remove traces.

The recorder retains two pages of up to 2,048 event batches each. Older batches collapse to the corrected input timeline, eight bytes per step in memory. This bounds the detailed history and preserves the route from cold boot. A fault depending on discarded predictions or host scheduling may fail to recur. The capture supports up to one million input steps. This is a diagnostic format, independent of local save slots and input REP files.

Use a compatible build with your own local game data. From a packaged game, put `--replay-netplay` first on the command line. In a source build the console driver accepts the same option. Use the paths for your build.

```powershell
.\mslug6_boot.exe --replay-netplay ".\logs\example.awtrace"
.\build\game\mslug6_lan.exe --config game/game.toml --replay-netplay example.awtrace
```

Replay runs offline on a temporary board. The driver rebuilds the prefix, then executes the retained save, load, advance and speculative batches with fresh process-local history handles. Check the log if the windowed build has no console.

| Console result | Meaning |
| --- | --- |
| `TRACE PASS` | All retained outputs, reuse decisions and the full final state agree with a completed recording. |
| `TRACE REPRODUCED` | The guest stopped again at the recorded PC and VBlank in the failing batch or during boot. |
| `TRACE INTERRUPTED` | Replay reached the interruption. Socket outages and the remote peer are outside offline replay. This result does not establish final state agreement. |

A divergent batch, missing expected guest fault, incompatible build or incomplete file returns an error. For an intentional recording, add `--record-netplay NEW_FILE` to each direct driver command with a different unused path per seat. This explicit request overrides the automatic capture switch.

To test two local drivers with temporary board files, injected delay, rollback, replay of both seats and truncated-file rejection, run from the source root with a prepared game.

```powershell
python framework/netplay/tests/lan.py build/game/mslug6_lan.exe --start 3200 --steps 240 --lag-ms 75 --jitter-ms 2 --pulse --realtime --require-rollback --check-traces
```

Add `--guest-executable PATH` to test another build. Use `--start` to select a game-specific start VBlank. The audio check uses SDL's dummy driver and cannot validate speakers or hardware latency.
