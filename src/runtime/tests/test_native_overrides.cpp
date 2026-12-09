#include <cstdint>
#include <limits>

#include "dream/runtime/mem/dc_memory.h"

#include "runtime/boot/patches/native_overrides.h"
#include <doctest.h>

namespace {

using dream::boot::native_sdivsi3;
using dream::boot::native_smodsi3;
using dream::boot::native_udivsi3;
using dream::boot::native_umodsi3;
using dream::boot::set_native_overrides_enabled;

}  // namespace

TEST_CASE("native_overrides: respects enable toggle and divide-by-zero fallback") {
    dream::sh4::Ctx c{};
    dream::mem::DcMemory m;

    set_native_overrides_enabled(false);
    c.r[1] = 100;
    c.r[0] = 7;
    CHECK(!native_sdivsi3(c, m));
    CHECK(!native_udivsi3(c, m));
    CHECK(!native_smodsi3(c, m));
    CHECK(!native_umodsi3(c, m));

    set_native_overrides_enabled(true);
    c.r[1] = 100;
    c.r[0] = 0;
    CHECK(!native_sdivsi3(c, m));
    CHECK(!native_udivsi3(c, m));
    CHECK(!native_smodsi3(c, m));
    CHECK(!native_umodsi3(c, m));
    set_native_overrides_enabled(false);
}

TEST_CASE("native_overrides: SHC division and modulo match exact signed/unsigned semantics") {
    dream::sh4::Ctx c{};
    dream::mem::DcMemory m;
    set_native_overrides_enabled(true);

    // Signed division: -100 / 7 = -14
    c.r[1] = static_cast<std::uint32_t>(-100);
    c.r[0] = 7;
    REQUIRE(native_sdivsi3(c, m));
    CHECK(static_cast<std::int32_t>(c.r[0]) == -14);
    CHECK(static_cast<std::int32_t>(c.r[1]) == -14);

    // Signed modulo: -100 % 7 = -2
    c.r[1] = static_cast<std::uint32_t>(-100);
    c.r[0] = 7;
    REQUIRE(native_smodsi3(c, m));
    CHECK(static_cast<std::int32_t>(c.r[0]) == -2);

    // INT32_MIN / -1 and INT32_MIN % -1 edge cases (no UB)
    c.r[1] = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::min());
    c.r[0] = static_cast<std::uint32_t>(-1);
    REQUIRE(native_sdivsi3(c, m));
    CHECK(static_cast<std::int32_t>(c.r[0]) == std::numeric_limits<std::int32_t>::min());

    c.r[1] = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::min());
    c.r[0] = static_cast<std::uint32_t>(-1);
    REQUIRE(native_smodsi3(c, m));
    CHECK(c.r[0] == 0);

    // Unsigned division & modulo: 0x80000005 / 10
    c.r[1] = 0x80000005u;
    c.r[0] = 10u;
    REQUIRE(native_udivsi3(c, m));
    CHECK(c.r[0] == (0x80000005u / 10u));

    c.r[1] = 0x80000005u;
    c.r[0] = 10u;
    REQUIRE(native_umodsi3(c, m));
    CHECK(c.r[0] == (0x80000005u % 10u));

    set_native_overrides_enabled(false);
}
