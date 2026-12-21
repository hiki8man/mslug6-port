# Capturing and replaying a PowerVR render sequence

Use this tool to inspect multiple `STARTRENDER` submissions between two
VBlankOut events, including draws that produce textures for later draws.
The capture hook runs in offline play. Replay uses its own 8 MiB VRAM buffer
and does not start a guest machine.

Build the `dream_render_sequence` target. The following PowerShell example
uses a single-configuration build and a game executable named `demo.exe`.
Choose a VBlank where the game draws and allow at least two more frames
before the watchdog stops the run.

```powershell
cmake --build build --target dream_render_sequence
.\build\game\demo.exe --config game/game.toml --capture-sequence scene.awseq --sequence-frame 120 --max-frames 122
.\build\framework\boot\dream_render_sequence.exe scene.awseq --inspect
.\build\framework\boot\dream_render_sequence.exe scene.awseq --out scene --backend dx11
```

Inspection is the default and works with `DREAM_RENDERER=OFF`. It checks the
file layout, cycle order, packet alignment, page indices and target bounds.
Each row lists the submission index, guest cycle, target, TA word count and
decoded geometry counts. A missing capture, malformed file, unavailable
backend or file I/O failure returns a nonzero exit status.

With `--out PREFIX`, a hidden window supplies the GPU context. Omit
`--backend` for the compiled default or choose a compiled backend from
`dx11`, `vulkan`, `dx9`, `dx9classic` and `opengl`. The output directory must
already exist. Files such as `scene-000-rtt.ppm` and `scene-001-frame.ppm`
show each raw draw at native scale before presentation or menu overlays.
RTT images are cropped to the target extent. Existing output files with
the same names are replaced.

The first submission saves the complete VRAM image. Each submission saves
the PVR registers and TA words, even for an empty list. Subsequent draws
apply only bytes that changed since the previous draw. In windowed capture
the comparison begins after synchronous RTT writeback. During replay the
selected backend renders each RTT, encodes it using the guest pixel format
and row pitch, and invalidates cached texels before the next draw.

The capture starts at VBlankOut N (default 0) and closes at the next one.
Stopping early saves only submissions already seen. The file records at
most 256 submissions and 16 MiB of TA data per submission. Byte comparisons
cannot distinguish a store of the same value from an untouched byte. For
effects that depend on earlier frames' GPU results, capture with `--window`
so the initial image includes those results. The tool does not replay game
patch callbacks, sprite filters, CPU execution or network prediction.

## Test an installed GPU without a game

This optional check renders three coloured bands to an ARGB4444 texture.
The next draw reads them with a 640-pixel pitch and 1024-pixel UV width.
The script checks both images against exact RGB values. Pass only backends
compiled into the executable and available on the test machine.

```powershell
python framework/boot/tests/replay_stride.py .\build\framework\boot\dream_render_sequence.exe dx11 vulkan dx9 opengl
```
