# Finding untranslated SH-4 functions

Ordinary builds stop on a missing translation by default. Set
`DREAM_RUNTIME_INTERPRETER=ON` to interpret missing SH-4 calls and
continuations in guest RAM and return to translated execution. A development build
with `DREAM_DEV_INTERPRETER=ON` also enables the fallback and adds tracing
and whole-program interpretation. Leave `--interpret` off when looking for
gaps in an existing translation.

## Player diagnostic file

A portable package records offline and netplay misses in `logs/miss_func.tsv`
beside the executable. No file is created during a fully translated run.
Sections identify the title, program fingerprint and translation plan. Columns
are `type` (call or resume), raw `target`, converted `link`, first caller `from`
and total `hits`. The first sighting triggers a write. Repeat hits merge at
board shutdown under a shared writer lock. An abrupt exit may lose pending
counts. Recording is best effort in read-only directories.

With the interpreter off, the first miss still reports the original fault.
With fallback enabled, the interpreter can continue through supported code.
The diagnostic file never changes translated code, netplay state or save data.
A developer launch with `--config` puts it under `logs/` by the settings file.

For a release with a replaceable `data/core.aot`, follow the
[translation update procedure](framework-aot.md#build-a-translation-fix)
after reviewing the miss. The player log is a report. The build expects
a separate, developer-reviewed `candidates.toml` for candidate imports.

## Review a developer fallback report and rebuild

In developer mode with interpreter fallback enabled, both offline and netplay
sessions write a local report beside the settings file, under
`discovery/mslug6-<image hash>/<timestamp>-<sequence>/`. No report is written
when all targets were translated. Closing two peers together creates separate
directories. Reports do not enter save states or network packets.

* `fallback.csv` lists raw call and resume PCs, linked addresses, the first
  and last caller, hit counts, interpreter runs and instruction totals. Skip
  the two header comments when reading the CSV. Nested calls count as hits.
  Their instructions count once in the enclosing interpreter run. Counts
  include work repeated during rollback and run-ahead.
* `candidates.toml` lists eligible call targets once per linked address.
  Continuations, unaligned or out-of-image targets, configured entries,
  exclusions and relocation destinations stay out. Each hit checks up to
  64 bytes at the entry against the original payload. A mismatch disqualifies
  every alias observed during that boot. For a manual import, review the
  rest of each function for dynamic code. The observer tracks up to 4,096
  raw target/kind pairs. A nonzero `dropped` count suppresses candidates.

Review the candidate list on the developer machine. To test the accepted
entries, configure a separate build explicitly.

```sh
cmake -S . -B build-review -DAW_TRANSLATION_CANDIDATES:FILEPATH=local/candidates.toml
cmake --build build-review
```

The translator checks the game ID, link address, payload length and content
fingerprint against the image it loaded. Only validated addresses enter
the in-memory discovery list. The source configuration stays unchanged.
This diagnostic fingerprint identifies accidental mismatches. Review
locally produced reports only. Clear the CMake option to return to the
original translation plan.

## Try it without a game

```sh
cmake -S . -B build-discovery -G Ninja -DAW_BUILD_GAME=OFF -DDREAM_RENDERER=OFF -DDREAM_DEV_INTERPRETER=ON
cmake --build build-discovery --target dream_runtime_tests dream_discovery_tests dream_fallback_tests
ctest --test-dir build-discovery -R "runtime.unit|boot.discovery|boot.fallback" --output-on-failure
```

The tests place short routines in RAM. They exercise indirect calls, nested
misses, return to translated code, address aliases and the discovery files.

## Inspect a prepared port

After [preparing the game](../README.md#prepare-the-rom-data), request a configuration
report from a headless run.

```sh
cmake -S . -B build-probe -G Ninja -DDREAM_RENDERER=OFF -DDREAM_DEV_INTERPRETER=ON
cmake --build build-probe --target mslug6_boot
./build-probe/game/mslug6_boot --config game/game.toml --max-frames 600 --suggest-config local/suggested.toml
```

For interactive testing add `-DDREAM_DEV_INTERPRETER=ON` to the
[window build](../README.md#windows) and use a fresh build directory.
The offline development window enables discovery automatically.

Each observed boot writes under `discovery/<timestamp>/` beside the settings
file, normally in `local/` with `--config game/game.toml` or beside the executable
in a portable package.

- `missing_functions.log` records the first call and resume misses at each
  address, their call sites, PR, frame and cycles. An optional
  `GameProfile::scene_id` callback adds a game-specific resource ID.
- `missing_functions.toml` appears when there are new call candidates inside
  the linked image. It folds address aliases, excludes known entries and
  keeps continuation addresses in the log only.
- `--suggest-config FILE` writes a separate report at shutdown. Review
  its entry and relocation suggestions against the log before using them.

Merge verified addresses into the existing `[functions].extra` list in
`game/game.toml`. Rebuild and repeat the same route with the interpreter
disabled to check the translated path. Keep the diagnostics local.
