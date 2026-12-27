# Reproducible checks for Metal Slug 6

These examples use PowerShell, Python 3 and the Metal Slug 6 targets.
Replace the executable names and paths with the ones from your build.
Keep game data, NVRAM, captures and generated reports outside version control.

## Find the first different VBlank

Start both runs with identical game data, settings, patch selection, RTC
seed and input replay. Give each copy a separate writable board directory
initialised from the same snapshot. Do not reuse the board modified by the
first run for the second.

```powershell
.\build\game\mslug6_boot.exe --config a/game.toml --rtc-seed 1700000000 --replay-input scene.rep --trace-from 2880 --max-frames 3480 --frame-trace a.csv --no-spin-skip
.\build\game\mslug6_boot.exe --config b/game.toml --rtc-seed 1700000000 --replay-input scene.rep --trace-from 2880 --max-frames 3480 --frame-trace b.csv
python tools/compare_frames.py a.csv b.csv
python tools/compare_frames.py a.csv b.csv --from-frame 2900 --to-frame 3100 --columns ram,vram,ta,pcm
```

Each row samples VBlankOut after the board callback. Even when no picture
was drawn, the row includes guest cycles, PC, SH-4 register state, Holly
interrupt state, main RAM, VRAM, sound RAM, ARM7 PC and registers, and PVR
registers. The draw count and TA digest cover submissions and their PVR
registers since the last row. The sample count and PCM digest cover AICA
stereo output before the host audio device. The first row covers the
interval since startup when tracing from zero.

Frame numbers must be consecutive. Both bounds are inclusive. A match
returns 0, a difference returns 1 and an invalid or truncated comparison
returns 2. The tool reports every differing selected field at the first
mismatch. A matching digest only covers the sampled data. A TA digest
cannot detect a GPU shader error. Other emulators would need an adapter
with the same sampling points, field layouts and hash algorithm.

Use [ordered draw capture](render-sequence.md) for rendering differences.
For a draw counted in row N, start the capture at N minus one. Keep timing
benchmarks separate from diagnostics because the trace scans memory every
VBlank.

## Collect SH-4 discovery evidence

Build the translator and runtime with `DREAM_DEV_INTERPRETER=ON` and
regenerate the translated units. Choose separate paths for each run.

```powershell
.\build\game\mslug6_boot.exe --config a/game.toml --max-frames 300 --coverage boot.log
.\build\game\mslug6_boot.exe --config b/game.toml --max-frames 600 --coverage play.log
python tools/merge_coverage.py boot.log play.log --out candidates.toml --report coverage.csv
```

Each log records the first occurrence of translated block ranges,
interpreted instructions, observed control transfers, exceptions, misses
and candidate function entries. Block ranges count entry into a translated
block. An early exit can leave part of it unexecuted. Native overrides do
not produce guest instruction coverage. The merge checks the game ID,
linked base, size and image digest, normalises repeated records and counts
the union in SH-4 halfwords. Only runtime-approved `seed` records go into
the review file. Continuations stay in the CSV. Review the candidates
against the game's existing function list before editing the profile.
The command never changes game.toml. See [discovery](discovery.md) for
interpreter fallback and the existing per-boot report.

## Check a polling optimisation

Polling optimisation is on by default in the launcher and in netplay.
Rebuild translated code to use it. The offline launcher accepts
`--no-spin-skip` for a baseline and `--spin-skip` to explicitly enable it.
It recognises a short load and test loop or a bounded path of reads,
comparisons and branches with empty delay slots. The latter must repeat
with identical integer registers and T bit on a trial iteration. Only
direct main RAM reads qualify. MMIO, writes, replay journaling and
indefinite scheduler deadlines prevent skipping. Whole iterations stop
before the next event, leaving the normal interrupt check in place.
Inspect the skip counter and compare the traces before timing a run.

## Verify rollback under packet loss

Use a build with netplay and a registered game. Both peers need compatible
simulation revisions. [Core revision 4](netplay.md#compatibility-checks)
keeps VBlank Out dispatch and resumable exception frames. After the initial
checkpoint the simulation skips AICA output mixing and DSP processing.
Guest PCM hashes cannot verify the local playback mixer. Rebuild both
peers and regenerate translated units before comparing results.
To disable polling optimisation on both peers for a baseline, set
`DREAM_SPIN_SKIP=0` in the launching process. Leave it unset or set it
to `1` for normal play.

```powershell
python framework/netplay/tests/lan.py .\build\game\mslug6_lan.exe --steps 240 --pulse --lag-ms 24 --jitter-ms 10 --loss-pct 3 --burst-every 67 --burst-count 2 --net-seed 42 --require-rollback
```

The delay is one-way. The simulator applies jitter, independent loss and
periodic bursts to outbound Gekko packets. Room setup, health messages and
load synchronisation use the control path. A seed repeats the decisions
for a given seat and packet number. Process scheduling can change packet
counts and rollback timing.

Every 60 steps the simulation fingerprints tracked memory and device state.
Resimulation replaces provisional samples. Peers compare matching confirmed
checkpoints for inputs, TA, PCM and state, with bounded asynchronous retries.
A mismatch reports the frame and field and stops the session. Missing
responses do not block gameplay. Check the reported count as well as the
final barrier, since a lost check is not evidence of a match.
