# Publishing this port

Short answer to "is there risk in publishing the source": the **code** is fine, the **game data
must not be published**, and the **translated units are game data** even though they are C++.

## What may be published

| Path | Licence / why |
|---|---|
| everything that came from dream-recomp (`runtime/`, `render/`, `audio/`, `translator/`, `cmake/`, `tools/`) | GPL-2.0, keep `LICENSE` |
| `aw/` (ROM board, G1 DMA, flash, board window, machine) | written for this port; GPL-2.0, with the MAME BSD-3 attribution in `docs/THIRD-PARTY.md` |
| `games/mslug6/mslug6.toml`, `games/mslug6/CMakeLists.txt`, `games/mslug6/symbols.tsv` | measurements and configuration, not game data |
| `tools/prepare_ms6.py`, `tools/awdec.py`, `tools/split_generated_unit.py` | the cipher is the published MAME implementation (BSD-3); the rest is ours |
| `docs/`, `scripts/` | ours |
| `third_party/libchdr`, `tomlplusplus`, `doctest` | their own permissive licences; keep their licence files |
| `third_party/win-deps` | redistributable SDK material, but 300+ files of it: document how to fetch it instead if you prefer a lean repo |

## What must never be published

| Path | Why |
|---|---|
| `games/mslug6/cart/*` (136 MB of chips) | the game's ROM data |
| `games/mslug6/extracted/mslug6_payload.bin` | decrypted game program |
| `games/mslug6/save/aw_flash.bin` | a flash image written by the game |
| `build*/games/mslug6/gen/*.cpp` (≈200 MB) | **translated game code**: mechanically derived from the program, so it is the game's code in another language. Shipping it is shipping the game |
| `build*/` in general | contains the above plus the binary |

`.gitignore` already covers all of these; the check before publishing is:

```
git status --ignored --short | findstr /i "cart extracted save gen"   # must list them as ignored
git ls-files | findstr /i "mslug6"                                    # must show only toml/CMakeLists/symbols
```

Nothing from the old `mslug6-port/` tree goes in: its device layer came from kofxi-port, which has
no licence, and the whole point of this rebuild is to not need it.

## Licence obligations when publishing

1. Ship `LICENSE` (GPL-2.0) and keep every source file's header intact.
2. Ship `docs/THIRD-PARTY.md` — it carries the MAME BSD-3 notice (Olivier Galibert, Andreas Naive,
   ElSemi, Deunan Knute, R. Belmont, Aaron Giles) for the behaviour `aw/` re-expresses.
3. If you publish binaries, the GPL requires the corresponding source to be available; the tag you
   built from is enough.
4. If you publish only source, no further obligation beyond the licence text.

## Residual risk (not a licence matter)

- **Trademark.** "Metal Slug" and its characters are SNK's. Describing what the port runs is fine;
  using the logo, key art or screenshots as repository branding is not. Keep the README factual and
  use no game imagery.
- **Distribution of the binary.** A binary that contains the translated game is a distribution of
  the game. Publishing the *source tree that builds it on the user's own dump* is the usual, safe
  shape: no game data, and the user supplies their own ROM.
- **Decryption tools.** `awdec.py` re-implements the public MAME cipher; MAME ships the same
  algorithm under BSD-3, so publishing it is no different from publishing MAME. It contains no
  keys other than the cartridge constant that is part of the public romset definition.
- **No assets, no fonts, no BIOS.** The old port shipped an overlay image and a font; this tree
  does not. Do not add any.
