# Native SH-4 Function Reimplementations & ADR 6 Fast Paths

This document describes the `game/native/` native reimplementation architecture for *Metal Slug 6* (`ax3001`), the ADR 6 `PR=0, SZ=0` floating-point fast-path specialization in `dream-translate`, and the verified semantics of each overridden guest function — including the `0x8c05e6ce` (`sprite_radix_sort`) 2048-bucket vs. 256-bucket analysis.

---

## 1. Architecture & Policy

- **Clean-room boundary (ADR 1)**: No proprietary Sega/Sammy SDK source code or headers may be committed. All native functions are clean-room C++ reimplementations written strictly from observed SH-4 disassembly and memory layout, using neutral module names.
- The [AW native library](native-helpers.md) implements nine reusable routines in
  [framework/native/helpers.cpp](../framework/native/helpers.cpp). The library has
  no title-specific addresses.
- The game registers all 18 entry addresses in
  [game/native/overrides.def](../game/native/overrides.def). Both the declarations
  and `dream-translate --hle-defs` consume this manifest.
  - [bindings.cpp](../game/native/bindings.cpp) forwards nine entries to the shared
    library and supplies the guest CRC table address.
  - [sys/table_ops.cpp](../game/native/sys/table_ops.cpp) owns the seven callbacks,
    bitmask, object and sprite helpers tied to this game's memory layout.
  - [game/render_ops.cpp](../game/native/game/render_ops.cpp) implements sprite
    sorting and map collision.
  - [native.h](../game/native/native.h) exposes the shared `set_enabled()` and
    `is_enabled()` switch. All 18 handlers honor `--no-native`.
- **Direct dispatch & incremental rebuilds**:
  - `dream-translate` emits the forward declaration and guard locally beside each overridden function wrapper (rather than in the shared preamble), so both direct C++ calls and indirect `jsr` calls hit the native handler with zero hash-table lookup.
  - `game/CMakeLists.txt` passes `HLE_DEFS` and `HLE_NAMESPACE` to `aw_add_game()`. `tools/translate.py` runs `game/hooks/apply.py` on the complete main unit before splitting. See [translation hooks](single-game.md#translation-hooks-run-before-splitting).
  - `tools/split_generated_unit.py` only overwrites a shard (`mslug6_part_XX.cpp`) when its content actually changes, so adding a new override in `overrides.def` only recompiles the affected shard(s).

---

## 2. Deep Dive: `0x8c05e6ce` (`sprite_radix_sort`) — Why 256 Buckets Is 100% Equivalent to 2048

### Guest Memory Layout
| Address | Size | Meaning |
| --- | --- | --- |
| `0x8c3869d8` | `N × 104` bytes | Sprite table; sorting key is `uint16_t` at offset `+0` of each 104-byte sprite struct |
| `0x8c3ba9d8` | 4,096 bytes (`2048 × uint16_t`) | Sprite draw-order index list **A** (input & final sorted output) |
| `0x8c3bb9de` | 2 bytes (`uint16_t`) | Active sprite count (`count`) |
| `0x8c3bb9e0` | 4,096 bytes (`2048 × uint16_t`) | Scratch index list **B** (Pass 1 output / Pass 2 input) |

### What the Original SH-4 Code Does (`0x8c05e6ce..0x8c05e8fa`)
1. Allocates **8,200 bytes** on the stack (`add #-8200, r15`):
   - `uint16_t hist_lo[2048]` at `r15 + 0` (4,096 bytes)
   - `uint16_t hist_hi[2048]` at `r15 + 4096` (4,096 bytes)
   - Loop temporaries at `r15 + 8192..8199`
2. If `count == 0`, restores `r15` and returns.
3. **Zero loop (`0x8c05e6ec..0x8c05e71c`)**: Clears `hist_lo[0..2047]` and `hist_hi[0..2047]`.
4. **Histogram loop (`0x8c05e740..0x8c05e7a4`)**: For `i = 0 .. count - 1`:
   - Reads `idx = listA[i]`, `key = sprite[idx].key` (`uint16_t`).
   - Increments `hist_hi[(key & 0xFF00u) >> 8]` (`and 0xFF00; shad -8`) — **always in `[0, 255]`**.
   - Increments `hist_lo[key & 0x00FFu]` (`extu.b`) — **always in `[0, 255]`**.
5. **Prefix-sum loop (`0x8c05e7c8..0x8c05e812`)**: Accumulates `hist_lo[b] += hist_lo[b - 1]` and `hist_hi[b] += hist_hi[b - 1]` for `b = 1 .. 2047`.
   - Because `hist_lo[256..2047]` and `hist_hi[256..2047]` are identically `0`, `hist_lo[255] == hist_lo[2047] == count` and `hist_hi[255] == hist_hi[2047] == count`.
6. **Pass 1 (`0x8c05e836..0x8c05e87a`)**: Iterates `i = hist_lo[2047] - 1` (`count - 1`) down to `0`, scatters `idx` into `listB[--hist_lo[key & 0xFFu]]`.
7. **Pass 2 (`0x8c05e8a4..0x8c05e8f0`)**: Iterates `i = count - 1` down to `0`, scatters `idx` from `listB[i]` back into `listA[--hist_hi[(key & 0xFF00u) >> 8]]`.

### Why 2048 Appeared in the Original Binary & Proof of Equivalence
- **Why 2048?** Both sprite index buffers (`0x8c3ba9d8` and `0x8c3bb9e0`) hold at most `2048` entries (`4096 / 2`), so the original 2006 code likely reused `#define SPRITE_MAX 2048` as the histogram array size (or originally experimented with an 11-bit radix `1 << 11 = 2048` and later switched the bitmask to 8-bit without shrinking the array/loop bound).
- **No limit on sprite count**: The bucket array size (`256`) bounds the **8-bit key digit** (`0..255`), not the number of sprites. Each bucket counter is `uint16_t` (capable of counting up to `65,535` sprites), while the game's own index buffers hold up to `2,048`.
- **No out-of-bounds risk**:
  - `key & 0xFFu` and `(key >> 8) & 0xFFu` are mathematically restricted to `[0, 255]`.
  - After prefix sums, `hist_lo[255] == hist_hi[255] == count`; decrementing before each write produces a strict permutation of `[0, count - 1]`.
  - Both `listB` (`0x8c3bb9e0`) and `listA` (`0x8c3ba9d8`) receive identical guest RAM writes to the original SH-4 code, while eliminating 1,792 useless bucket clears and prefix additions per frame (previously **6.07%** of active CPU time).

---

## 3. Complete Inventory of Current Native Overrides (18 Functions)

| Guest Addr | Handler | File | Role & Verification Notes |
| --- | --- | --- | --- |
| `0x8c1dd004` | `sdivsi3` | `framework/native/helpers.cpp` | Signed 32-bit div (`r1 / r0 -> r0, r1`), handles `INT32_MIN / -1`; falls back on `r0 == 0` |
| `0x8c1dd0b8` | `udivsi3` | `framework/native/helpers.cpp` | Unsigned 32-bit div (`r1 / r0 -> r0, r1`); falls back on `r0 == 0` |
| `0x8c1dd1b0` | `smodsi3` | `framework/native/helpers.cpp` | Signed 32-bit mod (`r1 % r0 -> r0`), handles `INT32_MIN % -1 = 0`; falls back on `r0 == 0` |
| `0x8c1dd278` | `umodsi3` | `framework/native/helpers.cpp` | Unsigned 32-bit mod (`r1 % r0 -> r0`); falls back on `r0 == 0` |
| `0x8c1dd330` | `movstr_si_even` | `framework/native/helpers.cpp` | SHC block copy jump table for even word counts (`r0 ∈ {0, 8, ..., 64}`), reverse word order |
| `0x8c1dd33c` | `movstr_si_odd` | `framework/native/helpers.cpp` | SHC block copy jump table for odd word counts (`r0 ∈ {4, 12, ..., 60}`), reverse word order |
| `0x8c1ddaba` | `aw_crc32` | `framework/native/helpers.cpp` | Table-driven CRC32 reading guest lookup table at `0x8ceb9f08` (length `uint16_t(r5)`) |
| `0x8c039f52` | `set_imask` | `framework/native/helpers.cpp` | Sets SH-4 `SR` IMASK bits `[7:4]` to `r4 & 0xF`, returns previous 4-bit mask in `r0` |
| `0x8c03fe00` | `cb_dispatch_noop` | `game/native/sys/table_ops.cpp` | Fast-paths callback table (`0x8c370a04 + r4*8`) when target is `0x8c03eb40` (`rts; nop`); falls back otherwise |
| `0x8c02102e` | `bitmask_slot_find` | `game/native/sys/table_ops.cpp` | `std::countr_one` free-slot scan on `0x8c37274c`; fast-forwards `c.cycles` to `c.next_event` when spinning in `fn_8c0213fe` (`c.pr == 0x8c021588`) with no-op callback slot 7 (`0x8c370a3c == 0x8c03eb40`) |
| `0x8c01b904` | `deref_u32` | `framework/native/helpers.cpp` | 3-instruction getter `r0 = *r4` |
| `0x8c01d516` | `obj_mask_check` | `game/native/sys/table_ops.cpp` | Checks whether `(r4 >> 8) & 0xFF` is in `[5..8]` or `[19..22]` |
| `0x8c01d5dc` | `obj_table_find` | `game/native/sys/table_ops.cpp` | Linear scan of 24-byte table (`*0x8c3656c0`, count `*0x8c3656c4`) matching `**(entry+12) == r4` |
| `0x8c01d614` | `obj_table_alloc` | `game/native/sys/table_ops.cpp` | Allocates first free 24-byte object entry (and optional 40-byte aux entry if `r5 != 0`); sets `*0x8c3656e0 = 7` on failure |
| `0x8c050364` | `sprite_slot_alloc` | `game/native/sys/table_ops.cpp` | Allocates first 24-byte slot with `(flags & 1) == 0` in `*(0x8c25ea20)` |
| `0x8c050430` | `sprite_list_push_front` | `game/native/sys/table_ops.cpp` | Doubly-linked list head insertion (`head_ptr=r4, tail_ptr=r5, node=r6`) |
| `0x8c05e6ce` | `sprite_radix_sort` | `game/native/game/render_ops.cpp` | 2-pass 8-bit LSD radix sort (see Section 2) |
| `0x8c0cdc8c` | `map_obj_hit_check` | `game/native/game/render_ops.cpp` | 72-entry map object screen-space hit test (`PR=0, SZ=0` fast path; falls back if `PR`/`SZ` set) |

---

## 4. ADR 6 `PR=0, SZ=0` Floating-Point Fast-Path Specialization

In `translator/src/emit/emit.cpp`, functions whose entry `FPSCR.PR` or `FPSCR.SZ` is unknown and that emit `>= 8` runtime FP mode branches now also emit a specialized `static void <name>__fp0(Ctx& c, Memory& m)` clone analyzed with `entry = {PR=0, SZ=0}` (Katana's default single-precision mode).

- The public wrapper checks `if ((c.fpscr & (FPSCR_PR | FPSCR_SZ)) == 0)` once at function entry and dispatches to `__fp0`; non-zero `PR`/`SZ` or interrupt/task resumes (`resume_pc != 0`) fall through to the general `__resume` body.
- Across *Metal Slug 6*, this emits **301** `__fp0` clones and eliminates all **852** runtime FP mode branches in the three largest map/render pipeline functions (`fn_8c0d08f2`: 520 → 0, `fn_8c0d6062`: 211 → 0, `fn_8c0cfcd8`: 121 → 0) without manually rewriting them.

---

## 5. Verification & Testing

- [`game/tests/test_native.cpp`](../game/tests/test_native.cpp) checks native handlers, edge cases, register preservation and fallback behavior. Build `mslug6_native_tests` and run `ctest --test-dir build -R game.native --output-on-failure`.
- **A/B verification**: Run `MetalSlug6.exe --unthrottled --fps` vs. `MetalSlug6.exe --unthrottled --fps --no-native` (and optionally `--sample 50000 --sample-file samples.txt`) to verify identical behavior and measure host speedup.
