# Optional native helpers

[`dream::native`](../framework/native/helpers.h) provides nine guest routines. A game
chooses which entry points to bind when translating its own image. Unregistered
entries keep the translated path. A project with no bindings needs no native library.

## Register a verified entry

Check the exact guest routine, calling convention, clobbered registers, memory
access order and cycle model against your build. A matching symbol name alone is
insufficient. Keep function addresses and data addresses in the game adapter.

1. Add a line to `game/native/overrides.def` for each selected entry. Use a literal
   hexadecimal address. These two addresses illustrate the format only.

   ```cpp
   NATIVE_OVERRIDE(0x00102000, sdivsi3)
   NATIVE_OVERRIDE(0x00103000, board_checksum)
   ```

2. For helpers with the standard signature, a game can set
   `HLE_NAMESPACE dream::native` directly and omit wrappers. For a mix of shared
   and local routines, choose a game namespace and define the functions in
   `game/native/bindings.cpp`. Supply the lookup table address from the game.

   ```cpp
   #include "native/helpers.h"

   namespace game::bindings {
   bool sdivsi3(dream::sh4::Ctx& c, dream::Memory& m) noexcept {
       return dream::native::sdivsi3(c, m);
   }

   bool board_checksum(dream::sh4::Ctx& c, dream::Memory& m) noexcept {
       constexpr std::uint32_t table = 0x00104000u; // Example only
       return dream::native::aw_crc32(c, m, table);
   }
   }  // namespace game::bindings
   ```

3. In `game/CMakeLists.txt`, add these arguments to the existing call.
   The manifest is read at translation time, so regenerate after editing it.

   ```cmake
   aw_add_game(
     SOURCES native/bindings.cpp
     LIBRARIES dream::native
     HLE_DEFS native/overrides.def
     HLE_NAMESPACE game::bindings
   )
   ```

4. Include `"native/helpers.h"` in `game/game.cpp`. Set
   `profile.set_native = dream::native::set_enabled` on the profile before
   returning it. The switch defaults to enabled. Local handlers should check
   `dream::native::is_enabled()` before touching guest state so that
   `--no-native` covers every registered entry.

## Handler contracts

The return value tells the translated wrapper whether the call completed. A
disabled handler, a zero divisor or an unsupported copy size returns `false`
without changing guest state. The wrapper then executes the translated body.
The following costs reproduce the supported routines' cycle estimates.

| Helper | Guest ABI | Cycles on success |
| --- | --- | --- |
| `sdivsi3`, `udivsi3` | Signed or unsigned `r1 / r0` into both registers | 80, 75 |
| `smodsi3`, `umodsi3` | Signed or unsigned `r1 % r0` into `r0`, preserve `r1` | 88, 82 |
| `movstr_si_even`, `movstr_si_odd` | Copy `r0` bytes from `r2` to `r1`, highest word first. Even sizes 0, 8, …, 64 and odd sizes 4, 12, …, 60 | 8 + 2 per word |
| `set_imask` | Replace SR bits 7–4 with the low nibble of `r4`, return old mask in `r0` | 20 |
| `deref_u32` | Read a guest word at `r4` into `r0` | 2 |
| `aw_crc32` | Buffer in `r4`, byte count in low half of `r5`, result in `r0`. The adapter supplies the guest address of 256 lookup words | 21 + 23 per byte |

Signed overflow on `INT32_MIN / -1` wraps to `INT32_MIN` with remainder zero.
The copy helpers preserve the original post-copy `r0` behavior, including the
final read at `r2 + 4` for sizes of at least eight bytes. Validate overlap and
side effects for the target routine before registration.

With `DREAM_BUILD_TESTS=ON`, build `dream_native_tests` and run
`ctest --test-dir <build> -R native.unit --output-on-failure`. The suite uses
synthetic memory and requires no cartridge or game adapter.
