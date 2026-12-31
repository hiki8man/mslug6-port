# Third-party notices

Atomiswave Recomp is based on [**dream-recomp**](https://github.com/phobos665/dream-recomp)
by phobos665. The upstream project provides the SH-4 static recompiler, runtime,
hardware emulation, rendering infrastructure and test suite. This fork adapts them
for the Atomiswave board and adds a single-game build system and optional rollback
netplay.

The framework uses the [GNU General Public License, version 2](LICENSE).
Individual components retain the terms in their source headers and license files.
The [collected notices](notices/THIRD_PARTY_LICENSES.txt) include the BSD,
MIT, zlib and public-domain texts for the components listed below.

## Hardware and runtime

- [Flycast](https://github.com/flyinghead/flycast) provided GPL-2.0 code and
  hardware references for SH-4, ARM7, AICA, PVR and memory emulation. The
  SH-4 sine coefficients come from Flycast's `fsca-table.h`. The upstream
  instruction tests also use results from Flycast's interpreter.
- The ARM7 instruction table in `framework/runtime/src/aica/arm7_ops.inc`
  comes through Flycast from VisualBoyAdvance. Copyright (C) 1999–2003
  Forgotten and (C) 2004 Forgotten and the VBA development team.
  The original GPL-2.0-or-later notice remains in the file.
- [MAME](https://github.com/mamedev/mame) provided the hardware reference
  for the cartridge board, G1 DMA, flash and AICA. The board and
  `tools/awdec.py` implement the cartridge cipher from `awboard.cpp`.
  The [BSD-3-Clause notices](notices/THIRD_PARTY_LICENSES.txt) identify
  the individual authors of `awboard.cpp`, `naomig1.cpp`, `naomirom.cpp`,
  `naomibd.cpp`, `intelfsh.cpp`, `aica.cpp` and `aicadsp.cpp`.
  The separate [Atomiswave driver](https://github.com/mamedev/mame/blob/master/src/mame/sega/dc_atomiswave.cpp)
  is LGPL-2.1-or-later. It served as a reference for register behavior only.

## Network, input and display

- [GekkoNet](https://github.com/HeatXD/GekkoNet) by Jamie Meyer handles
  rollback session events. The [pinned source and changes](third_party/GekkoNet/UPSTREAM.txt)
  describe the local extensions. GekkoNet uses BSD-2-Clause and its bundled
  zpp component by Eyal Z uses MIT.
- [Dear ImGui](https://github.com/ocornut/imgui) by Omar Cornut provides
  the UI and rendering backends under MIT. Its source also contains Sean
  Barrett's stb headers, Tristan Grimmer's ProggyClean font, gl3w and
  declarations from the Khronos OpenGL Registry.
- [SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB)
  supplies the Windows mapping subset under the zlib license. The subset
  excludes the generic XInput mapping. GSC2007 contributed the Rev. 3
  opposite-direction input rule.
- [SDL3](https://github.com/libsdl-org/SDL) supplies windowing, input and
  audio as an external dependency. The collected notices include the
  zlib notice for SDL 3.4.22. Use the matching notice if packaging a
  different version. The optional Windows compatibility build uses
  [YY-Thunks](https://github.com/Chuyu-Team/YY-Thunks) under MIT.

## Sprite filters

- `framework/render/shaders/sprite_xbrz.inc` adapts the
  [2×](https://github.com/hrydgard/ppsspp/blob/master/assets/shaders/tex_2xbrz.csh)
  and [4×](https://github.com/hrydgard/ppsspp/blob/master/assets/shaders/tex_4xbrz.csh)
  GPU texture shaders from PPSSPP, GPL-2.0-or-later. Copyright (C) 2014–2016
  DeSmuME team and (C) 2011/2016 Hyllian. The corner coverage weights
  follow [xBRZ](https://github.com/hrydgard/ppsspp/blob/master/ext/xbrz/xbrz.cpp),
  copyright (C) Zenju, distributed under the GNU GPL.
- `framework/render/shaders/sprite_scale_nx_plus.inc` implements Andrea
  Mazzoleni's [Scale2x rules](https://www.scale2x.it/algorithm). Hawkynt's
  [ScaleNxPlus](https://github.com/Hawkynt/C--FrameworkExtensions/blob/89c3f77fb80bef1b0b5c37e44e638816a03d6541/System.Drawing.Extensions/ColorProcessing/Resizing/Rescalers/ScaleNxPlus.cs)
  served as the algorithm reference for subpixel interpolation. The shader
  carries its own GPL-2.0-or-later header.

## Configuration, storage and tests

- [toml++](https://github.com/marzer/tomlplusplus) by Mark Gillard parses
  configuration. It uses the MIT license and credits Bjoern Hoehrmann's
  [UTF-8 decoder](https://bjoern.hoehrmann.de/utf-8/decoder/dfa/#license).
- [libchdr](https://github.com/rtissera/libchdr) by Romain Tisserand
  provides CHD support and includes MAME CHD code by Aaron Giles.
  Both carry BSD-3-Clause notices. Bundled dependencies include the
  public-domain LZMA SDK, miniz (MIT and public-domain portions),
  [Zstandard 1.5.7](https://github.com/meta/zstd/blob/v1.5.7/LICENSE)
  (BSD-3-Clause or GPLv2) and dr_flac (public domain or MIT No Attribution).
- [LZMA SDK 26.06](https://www.7-zip.org/sdk.html) by Igor Pavlov supplies
  the public-domain [C decoder subset](third_party/lzma-sdk-26.06/UPSTREAM.txt)
  for reading 7z cartridge dumps.
- [doctest](https://github.com/doctest/doctest) by Viktor Kirilov provides
  the unit test framework under MIT.
- [sh4_fpu_approx](third_party/sh4_fpu_approx/UPSTREAM.txt) by Stefanos
  Kornilios Mitsis Poiitidis provides an independent model for the optional
  [SH-4 floating-point comparison](tests/sh4/reference/README.md). Its
  [MIT notice](third_party/sh4_fpu_approx/sh4_fpu_approx.h) is included in
  the original header. Only the standalone comparison links this model.
