# Finding untranslated SH-4 functions

Enable `DREAM_DEV_INTERPRETER` in a separate development build. The default
build reports a missing call and stops. A development build runs translated
code normally, interprets a missing target from guest memory and can return
to translated code. Leave `--interpret` off for this workflow. That switch
requests interpretation of the whole program.

## Try it without a game

```sh
cmake -S . -B build-discovery -G Ninja -DAW_BUILD_GAME=OFF -DDREAM_RENDERER=OFF -DDREAM_DEV_INTERPRETER=ON
cmake --build build-discovery --target dream_runtime_tests dream_discovery_tests
ctest --test-dir build-discovery -R "runtime.unit|boot.discovery" --output-on-failure
```

The tests place short routines in RAM. They exercise indirect calls, nested
misses, return to translated code, address aliases and the discovery files.

## Inspect a prepared port

Follow the [adapter guide](single-game.md) and supply your own prepared
program. A headless run can request a
configuration report explicitly.

```sh
cmake -S . -B build-probe -G Ninja -DDREAM_RENDERER=OFF -DDREAM_DEV_INTERPRETER=ON
cmake --build build-probe --target mslug6_boot
./build-probe/game/mslug6_boot --config game/game.toml --max-frames 600 --suggest-config local/suggested.toml
```

For interactive testing add `-DDREAM_DEV_INTERPRETER=ON` to the
[window build](../README.md#windows) and use a fresh build directory.
The offline window enables discovery automatically. The game entry point
must already have a translation.

Each observed boot writes under `discovery/<timestamp>/` beside the settings
file, normally in `local/` for a source build or `data/` for a package.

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
