# Third-party code

The [framework notices](../THIRD_PARTY_NOTICES.md) and [license texts](../notices/THIRD_PARTY_LICENSES.txt)
ship with the desktop package. Both Windows packages use [GekkoNet](../third_party/GekkoNet/UPSTREAM.txt)
(BSD-2-Clause) and its bundled zpp component (MIT).

This build started from dream-recomp (GPL-2.0, see `LICENSE`) and carries no code from the KOF XI
port. The hardware descriptions it was written against are third-party and are listed here.

## YY-Thunks (MIT)

The Windows compatibility builds link [YY-Thunks](https://github.com/Chuyu-Team/YY-Thunks)
for older Windows API support. The package includes its
[MIT license](../third_party/YY-Thunks-LICENSE.txt).

## MAME (BSD-3-Clause)

Portions of `framework/aw/` express behaviour from these MAME sources:

- `src/mame/sega/awboard.cpp` — Atomiswave ROM board registers and the cartridge cipher.
  Copyright Olivier Galibert, Andreas Naive.
- `src/mame/sega/naomig1.cpp` — G1 DMA engine. Copyright Olivier Galibert.
- `src/mame/sega/naomirom.cpp`, `src/mame/sega/naomibd.cpp` — ROM board layout. Copyright
  Olivier Galibert, ElSemi.
- `src/devices/machine/intelfsh.cpp` — flash command state machine. Copyright Aaron Giles.
- `src/devices/sound/aica.cpp`, `src/devices/sound/aicadsp.cpp` — AICA mixing and effect DSP.
  Copyright ElSemi, Deunan Knute, R. Belmont.
- `src/mame/sega/dc_atomiswave.cpp` — the board window at 0x600000 and the memory map (this file is
  LGPL-2.1+; only the register semantics were used).

Redistribution and use in source and binary forms, with or without modification, are permitted
provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this list of conditions
   and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright notice, this list of
   conditions and the following disclaimer in the documentation and/or other materials provided
   with the distribution.
3. Neither the name of the copyright holder nor the names of its contributors may be used to
   endorse or promote products derived from this software without specific prior written
   permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND
FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR
CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER
IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT
OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

`tools/awdec.py` is a direct port of the same MAME cipher and carries the same notice.

## Vendored dependencies

- `framework/render/shaders/sprite_scale_nx_plus.comp` implements the Scale2x pixel selection rules with
  ScaleNxPlus subpixel interpolation. Its 4× path adds a classic Scale2x step before Plus.
  It blends premultiplied RGBA and stores straight RGBA for point sampling during sprite draws.
  [Scale2x algorithm](https://www.scale2x.it/algorithm) · [ScaleNxPlus reference](https://github.com/Hawkynt/C--FrameworkExtensions/blob/89c3f77fb80bef1b0b5c37e44e638816a03d6541/System.Drawing.Extensions/ColorProcessing/Resizing/Rescalers/ScaleNxPlus.cs)
- `framework/render/shaders/sprite_xbrz.comp` uses the GPL-2.0-or-later
  [PPSSPP 2×](https://github.com/hrydgard/ppsspp/blob/master/assets/shaders/tex_2xbrz.csh) and
  [4× texture shaders](https://github.com/hrydgard/ppsspp/blob/master/assets/shaders/tex_4xbrz.csh)
  by the DeSmuME team and Hyllian. This adaptation writes premultiplied RGBA to cached Vulkan
  images so sprite edges can be sampled before the game's blend operation. It also uses corner
  coverage weights from Zenju's
  [xBRZ scaler](https://github.com/hrydgard/ppsspp/blob/master/ext/xbrz/xbrz.cpp).
- `third_party/imgui` — Dear ImGui (MIT), its own `LICENSE.txt`.
- [SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB) — The bundled
  [Windows GUID subset](../third_party/SDL_GameControllerDB/gamecontrollerdb.txt) omits the
  generic XInput rule and other platforms. It only adds mappings missing from SDL.
  [zlib license](../third_party/SDL_GameControllerDB/LICENSE), © 1997–2025 Sam Lantinga.
- `third_party/libchdr` — BSD-3-Clause (including bundled `miniz`, MIT), its own `LICENSE.txt`.
- [Zstandard 1.5.7](https://github.com/meta/zstd/blob/v1.5.7/LICENSE) — BSD-3-Clause or GPLv2. The Windows AOT loader links a decoder from the bundled libchdr dependencies.
- [LZMA SDK 26.06](https://www.7-zip.org/sdk.html) — Igor Pavlov's public-domain [C decoder subset](../third_party/lzma-sdk-26.06/UPSTREAM.txt) reads 7Z cartridge archives.
- `third_party/tomlplusplus` — MIT, its own `LICENSE`.
- `third_party/doctest` — MIT, its own `LICENSE.txt`.
- `third_party/win-deps` — Khronos Vulkan-Headers (Apache-2.0), SDL3 (zlib), glslang (various
  permissive licences, see the packages).

## Game data

No game data is distributed with this repository. The owner supplies a lawful cartridge dump.
Source builds use `local/rom/` and `local/extracted/`. Portable builds read loose chips, ZIP or 7Z archives
from `data/`. The board stores persistent flash and SRAM in the respective `nvram/` directory.
