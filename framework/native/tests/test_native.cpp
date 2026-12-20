#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/sh4/ops.h"

#include "doctest.h"
#include "native/helpers.h"

namespace {

using namespace dream::native;
using dream::mem::DcMemory;
using dream::sh4::Ctx;
constexpr std::uint32_t kBuffer = 0x0c001000u;

TEST_CASE("Native helpers leave the guest untouched when disabled") {
    DcMemory mem;
    Ctx c{};
    c.r[0] = 8;
    c.r[1] = kBuffer;
    c.r[2] = kBuffer + 64;
    c.r[4] = kBuffer;
    c.r[5] = 1;
    mem.write32(kBuffer, 42);
    const auto original = c;
    set_enabled(false);
    CHECK_FALSE(is_enabled());
    CHECK_FALSE(sdivsi3(c, mem));
    CHECK_FALSE(udivsi3(c, mem));
    CHECK_FALSE(smodsi3(c, mem));
    CHECK_FALSE(umodsi3(c, mem));
    CHECK_FALSE(movstr_si_even(c, mem));
    CHECK_FALSE(set_imask(c, mem));
    CHECK_FALSE(deref_u32(c, mem));
    CHECK_FALSE(aw_crc32(c, mem, kBuffer + 256));
    c.r[0] = 4;
    CHECK_FALSE(movstr_si_odd(c, mem));
    CHECK(c.r[0] == 4u);
    c.r[0] = 8;
    set_enabled(true);
    CHECK(std::memcmp(&original, &c, sizeof(c)) == 0);
    CHECK(mem.read32(kBuffer) == 42u);
}

TEST_CASE("SHC arithmetic preserves register conventions and charges the original cycles") {
    DcMemory mem;
    Ctx c{};
    c.r[1] = 0x80000000u;
    CHECK_FALSE(sdivsi3(c, mem));
    CHECK_FALSE(udivsi3(c, mem));
    CHECK_FALSE(smodsi3(c, mem));
    CHECK_FALSE(umodsi3(c, mem));
    CHECK(c.cycles == 0u);
    CHECK(c.r[1] == 0x80000000u);
    c.r[0] = 0xffffffffu;
    REQUIRE(sdivsi3(c, mem));
    CHECK(c.r[0] == 0x80000000u);
    CHECK(c.r[1] == c.r[0]);
    CHECK(c.cycles == 80u);
    c.r[0] = 0xffffffffu;
    REQUIRE(smodsi3(c, mem));
    CHECK(c.r[0] == 0u);
    CHECK(c.r[1] == 0x80000000u);
    CHECK(c.cycles == 168u);
    c.r[0] = 7;
    c.r[1] = 0u - 100u;
    REQUIRE(smodsi3(c, mem));
    CHECK(c.r[0] == 0u - 2u);
    CHECK(c.r[1] == 0u - 100u);
    c.r[0] = 4;
    c.r[1] = 0xffffffffu;
    REQUIRE(udivsi3(c, mem));
    CHECK(c.r[0] == 0x3fffffffu);
    CHECK(c.r[1] == c.r[0]);
    CHECK(c.cycles == 331u);
    c.r[0] = 4;
    REQUIRE(umodsi3(c, mem));
    CHECK(c.r[0] == 3u);
    CHECK(c.r[1] == 0x3fffffffu);
    CHECK(c.cycles == 413u);
}

TEST_CASE("SHC copies validate word counts and copy high words first") {
    DcMemory mem;
    for (std::uint32_t n = 0; n <= 72; ++n) {
        for (std::uint32_t i = 0; i <= 17; ++i) mem.write32(kBuffer + 4 * i, 100u + i);
        Ctx c{};
        c.r[0] = n;
        c.r[1] = kBuffer + 4;
        c.r[2] = kBuffer;
        c.r[3] = 123;
        const bool even = n <= 64 && n % 8 == 0;
        const bool odd = n <= 60 && n % 8 == 4;
        if (!even)
            CHECK_FALSE(movstr_si_even(c, mem));
        if (!odd)
            CHECK_FALSE(movstr_si_odd(c, mem));
        CHECK(c.r[0] == n);
        CHECK(c.cycles == 0u);
        CHECK(mem.read32(kBuffer + 4) == 101u);
        if (!even && !odd)
            continue;
        REQUIRE((even ? movstr_si_even : movstr_si_odd)(c, mem));
        for (std::uint32_t i = 0; i < n / 4; ++i)
            CHECK(mem.read32(kBuffer + 4 + 4 * i) == 100u + i);
        CHECK(mem.read32(kBuffer + 4 + n) == 101u + n / 4);
        CHECK(c.r[0] == (n < 8 ? 0u : 100u));
        CHECK(c.r[1] == kBuffer + 4);
        CHECK(c.r[2] == kBuffer);
        CHECK(c.r[3] == 123u);
        CHECK(c.cycles == 8u + n / 2);
    }
}

TEST_CASE("SH-4 helpers preserve unrelated status bits and use the guest memory bus") {
    DcMemory mem;
    Ctx c{};
    dream::sh4::write_sr(c, 0x3a3u);
    const auto before = dream::sh4::read_sr(c);
    c.r[4] = 0xf2;
    REQUIRE(set_imask(c, mem));
    CHECK(c.r[0] == 10u);
    CHECK(dream::sh4::read_sr(c) == ((before & ~0xf0u) | 0x20u));
    CHECK(c.cycles == 20u);
    mem.write32(kBuffer, 0x12345678u);
    c.r[4] = kBuffer;
    REQUIRE(deref_u32(c, mem));
    CHECK(c.r[0] == 0x12345678u);
    CHECK(c.cycles == 22u);
}

TEST_CASE("Board CRC reads the adapter's table and the low half of r5 on every call") {
    DcMemory mem;
    Ctx c{};
    c.r[4] = kBuffer;
    c.r[5] = 0x10000;
    constexpr auto table = kBuffer + 1024;
    REQUIRE(aw_crc32(c, mem, table));
    CHECK(c.r[0] == 0u);
    CHECK(c.cycles == 21u);
    mem.write8(kBuffer, 0xfe);
    c.r[5] |= 1;
    mem.write32(table + 4, 0x12345678u);
    mem.write32(table + 1024 + 4, 0xfedcba98u);
    REQUIRE(aw_crc32(c, mem, table));
    CHECK(c.r[0] == ~(0x12345678u ^ 0xffffffu));
    REQUIRE(aw_crc32(c, mem, table + 1024));
    CHECK(c.r[0] == ~(0xfedcba98u ^ 0xffffffu));
    CHECK(c.r[4] == kBuffer);
    CHECK(c.r[5] == 0x10001u);
    CHECK(c.cycles == 109u);
}

}  // namespace
