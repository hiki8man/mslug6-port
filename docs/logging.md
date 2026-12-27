# Runtime logs

The game and the netplay driver write to `logs/` beside the executable. Each launch has its own file, named with local time in milliseconds and the process ID, for example `20261221-203015-034-12480.log`. Restarts inside the app, renderer changes, the lobby and matches share that file. For two local players, look for `seat=1` and `seat=2` in separate files.

In [DLL builds](framework-aot.md#inspect-a-package-before-launch), the launcher owns the log writer and Windows exception handler. It reads the logging preferences before loading the DLL. The portable layout uses `config.toml` beside the launcher and falls back to `data/config.toml` when the root file is absent. A developer profile selects the configuration beside its cartridge directory. The DLL forwards messages to the same log throughout play. Static builds start logging in the driver.

Look for `stage=framework-load` with a Windows error code when module loading fails, `stage=framework-interface` for a mismatched package and `stage=core` for a core preparation failure. The launcher keeps raw paths, arguments and exception details out of these records.

By default the file contains startup information, the selected graphics backend, device and save errors, match settings, load barriers, rollback and audio totals. For a confirmed mismatch it includes the frame and the two input, draw-command, guest PCM and state digests. Each file is limited to 5 MiB. At startup the logger retains the latest ten matching files and skips active writers. An unwritable log directory does not prevent play.

A missing SH-4 translation can also produce [`logs/miss_func.tsv`](discovery.md#player-diagnostic-file). This separate report lives under `logs/` beside the executable for portable runs and under `local/logs/` with `--config game/game.toml`.

During a core 4 match, the guest PCM digest covers the simulation's silent output. It can reveal sample-count differences. Checking audible playback requires a separate capture of the confirmed mixer.

## Configuration

Close the game before editing `config.toml` beside the executable in a portable build or `local/config.toml` in a source checkout. The following optional settings enable extra netplay and rollback detail for the next launch. Omit the module section for normal use.

```toml
[logging]
enabled = true
level = "info"
crash_dump = false

[logging.modules]
netplay = "debug"
rollback = "debug"
```

- Set `enabled = false` to disable both the file writer and the game's Windows exception handler.
- Levels from most to least verbose are `trace`, `debug`, `info` (default), `warn` and `error`. A module override replaces the global threshold for that module. Use lowercase names.
- Modules are `core`, `aw`, `cpu`, `video`, `audio`, `input`, `state`, `netplay`, `rollback` and `game`. The rollback debug level adds individual corrections. Video trace records each offline draw and can fill a file quickly.
- Settings are local to the host. They do not change the network handshake, saved machine state or replay inputs.

## Diagnostics and privacy

The log omits player addresses, absolute file paths, raw button sequences and save contents. Review logs before sharing. Existing command-line output, developer discovery reports and explicit traces are separate and may include local paths.

A failed direct IP match can also save a separate [netplay trace](netplay-diagnostics.md) in this directory. It contains both players' game inputs. Set `DREAM_NETPLAY_TRACE=0` before launch to disable automatic traces. Trace files stay local and are outside text log rotation. Delete them manually when finished.

On Windows the exception handler attempts to append the exception code directly. Only an explicit `crash_dump = true` enables a same-name `.dmp` through the system copy of DbgHelp. Dumps can contain private process memory. They are never uploaded or removed by the text-log retention policy. Delete them manually when finished. A hard process kill or severe fault can prevent a dump or lose queued lines.

## Developer notes

Use `#include "dream/log.h"` and a fixed format string such as `DREAM_LOG_INFO(Video, "Renderer=%s", backend_name)`. The macros skip disabled arguments. Keep emulated work, input reads and side effects out of logging expressions. Collect audio counters in the callback and report them from their owner. Emit match events from confirmed steps or session boundaries to avoid repeated messages during re-execution.

The bounded queue drains on a worker after at most 250 ms of batching, sooner for errors or a full batch. It reserves space for errors, counts dropped entries and suppresses consecutive identical warnings in each module for one second. Normal shutdown joins the worker. The launcher owns one `dream::log::Session` outside all boot loops and worker lifetimes.
