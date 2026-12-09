#include <cstdint>
#include <cstring>
#include <limits>

#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "game/native/native.h"

namespace {

using namespace dream::mslug6::native;
using dream::mem::DcMemory;
using dream::sh4::Ctx;

struct NativeGuard {
    explicit NativeGuard(bool enabled = true) { set_enabled(enabled); }
    ~NativeGuard() { set_enabled(true); }
};

TEST_CASE("native: disabled toggle and divide-by-zero fall back cleanly") {
    NativeGuard guard(false);
    Ctx c{};
    DcMemory mem;
    c.r[1] = 100;
    c.r[0] = 7;
    CHECK(!sdivsi3(c, mem));
    CHECK(!udivsi3(c, mem));
    CHECK(!smodsi3(c, mem));
    CHECK(!umodsi3(c, mem));
    CHECK(!movstr_si_even(c, mem));
    CHECK(!movstr_si_odd(c, mem));
    CHECK(!aw_crc32(c, mem));
    CHECK(!obj_table_find(c, mem));
    CHECK(!obj_table_alloc(c, mem));
    CHECK(!sprite_slot_alloc(c, mem));

    set_enabled(true);
    c.r[0] = 0;
    CHECK(!sdivsi3(c, mem));
    CHECK(!udivsi3(c, mem));
    CHECK(!smodsi3(c, mem));
    CHECK(!umodsi3(c, mem));
}

TEST_CASE("native: shc_crt div/mod match SH-4 ABI") {
    NativeGuard guard(true);
    Ctx c{};
    DcMemory mem;

    // sdivsi3: -100 / 7 = -14
    c.r[1] = static_cast<std::uint32_t>(-100);
    c.r[0] = 7u;
    REQUIRE(sdivsi3(c, mem));
    CHECK(static_cast<std::int32_t>(c.r[0]) == -14);
    CHECK(c.r[1] == c.r[0]);

    // sdivsi3 INT32_MIN / -1 wraps without UB
    c.r[1] = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::min());
    c.r[0] = 0xFFFFFFFFu;
    REQUIRE(sdivsi3(c, mem));
    CHECK(c.r[0] == static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::min()));

    // udivsi3
    c.r[1] = 0x80000000u;
    c.r[0] = 4u;
    REQUIRE(udivsi3(c, mem));
    CHECK(c.r[0] == 0x20000000u);
    CHECK(c.r[1] == 0x20000000u);

    // smodsi3: -100 % 7 = -2, INT32_MIN % -1 = 0
    c.r[1] = static_cast<std::uint32_t>(-100);
    c.r[0] = 7u;
    REQUIRE(smodsi3(c, mem));
    CHECK(static_cast<std::int32_t>(c.r[0]) == -2);

    c.r[1] = static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::min());
    c.r[0] = 0xFFFFFFFFu;
    REQUIRE(smodsi3(c, mem));
    CHECK(c.r[0] == 0u);

    // umodsi3
    c.r[1] = 0xFFFFFFFFu;
    c.r[0] = 10u;
    REQUIRE(umodsi3(c, mem));
    CHECK(c.r[0] == (0xFFFFFFFFu % 10u));
}

TEST_CASE("native: shc_crt movstr_si even and odd copy words accurately") {
    NativeGuard guard(true);
    DcMemory mem;
    constexpr std::uint32_t kSrc = 0x8c100000u;
    constexpr std::uint32_t kDst = 0x8c100100u;

    for (std::uint32_t i = 0; i < 16; ++i) mem.write32(kSrc + i * 4u, 0xA0000000u + i);

    // Even: 64 bytes
    Ctx c{};
    c.r[0] = 64u;
    c.r[1] = kDst;
    c.r[2] = kSrc;
    c.r[3] = 0x12345678u;
    REQUIRE(movstr_si_even(c, mem));
    for (std::uint32_t i = 0; i < 16; ++i) CHECK(mem.read32(kDst + i * 4u) == 0xA0000000u + i);
    CHECK(c.r[1] == kDst);
    CHECK(c.r[2] == kSrc);
    CHECK(c.r[3] == 0x12345678u);
    CHECK(c.r[0] == 0xA0000001u);

    // Odd: 12 bytes
    constexpr std::uint32_t kDst2 = 0x8c100200u;
    c.r[0] = 12u;
    c.r[1] = kDst2;
    c.r[2] = kSrc;
    REQUIRE(movstr_si_odd(c, mem));
    for (std::uint32_t i = 0; i < 3; ++i) CHECK(mem.read32(kDst2 + i * 4u) == 0xA0000000u + i);
    CHECK(mem.read32(kDst2 + 12u) == 0u);

    // Odd: 4 bytes
    constexpr std::uint32_t kDst3 = 0x8c100300u;
    c.r[0] = 4u;
    c.r[1] = kDst3;
    c.r[2] = kSrc;
    REQUIRE(movstr_si_odd(c, mem));
    CHECK(mem.read32(kDst3) == 0xA0000000u);
    CHECK(c.r[0] == 0u);

    // Out-of-range sizes fall back
    c.r[0] = 68u;
    CHECK(!movstr_si_even(c, mem));
    c.r[0] = 8u;
    CHECK(!movstr_si_odd(c, mem));
}

TEST_CASE("native: aw_crc32 matches IEEE 802.3 check value") {
    NativeGuard guard(true);
    DcMemory mem;
    // Populate guest CRC32 table at 0x8ceb9f08
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t v = i;
        for (int b = 0; b < 8; ++b) v = (v & 1u) ? (0xEDB88320u ^ (v >> 1)) : (v >> 1);
        mem.write32(0x8ceb9f08u + i * 4u, v);
    }
    constexpr std::uint32_t kBuf = 0x8c110000u;
    const char* msg = "123456789";
    for (std::uint32_t i = 0; i < 9; ++i) mem.write8(kBuf + i, static_cast<std::uint8_t>(msg[i]));

    Ctx c{};
    c.r[4] = kBuf;
    c.r[5] = 9u;
    REQUIRE(aw_crc32(c, mem));
    CHECK(c.r[0] == 0xCBF43926u);
}

TEST_CASE("native: obj_table_find, obj_table_alloc, and sprite_slot_alloc") {
    NativeGuard guard(true);
    DcMemory mem;
    constexpr std::uint32_t kObjBase = 0x8c120000u;
    constexpr std::uint32_t kAuxBase = 0x8c121000u;
    constexpr std::uint32_t kKeyPtr = 0x8c122000u;
    constexpr std::uint32_t kOutEntry = 0x8c123000u;
    constexpr std::uint32_t kOutAux = 0x8c123004u;

    mem.write32(0x8c3656c0u, kObjBase);
    mem.write32(0x8c3656c4u, 4u);
    mem.write32(0x8c3656c8u, kAuxBase);
    mem.write32(0x8c3656ccu, 2u);

    // Occupy slot 0 with key 0x55AA1122
    mem.write32(kKeyPtr, 0x55AA1122u);
    mem.write32(kObjBase + 12u, kKeyPtr);

    Ctx c{};
    c.r[4] = 0x55AA1122u;
    REQUIRE(obj_table_find(c, mem));
    CHECK(c.r[0] == 0u);

    c.r[4] = 0xDEADBEEFu;
    REQUIRE(obj_table_find(c, mem));
    CHECK(c.r[0] == 0xFFFFFFFFu);

    // Aux slot 0 occupied (0), slot 1 free (-1)
    mem.write32(kAuxBase, 0u);
    mem.write32(kAuxBase + 40u, 0xFFFFFFFFu);

    c.r[4] = kOutEntry;
    c.r[5] = kOutAux;
    REQUIRE(obj_table_alloc(c, mem));
    CHECK(c.r[0] == 1u);
    CHECK(mem.read32(kOutEntry) == kObjBase + 24u);
    CHECK(mem.read32(kOutAux) == kAuxBase + 40u);

    // Aux full -> sets error 7 and returns -1
    mem.write32(kAuxBase + 40u, 1u);
    c.r[4] = kOutEntry;
    c.r[5] = kOutAux;
    REQUIRE(obj_table_alloc(c, mem));
    CHECK(c.r[0] == 0xFFFFFFFFu);
    CHECK(mem.read32(0x8c3656e0u) == 7u);

    // sprite_slot_alloc
    constexpr std::uint32_t kSprites = 0x8c130000u;
    mem.write32(0x8c25ea00u + 8u, 2u);
    mem.write32(0x8c25ea00u + 32u, kSprites);
    mem.write16(kSprites, 1u);        // slot 0 in use
    mem.write16(kSprites + 24u, 0u);  // slot 1 free

    REQUIRE(sprite_slot_alloc(c, mem));
    CHECK(c.r[0] == kSprites + 24u);
    CHECK(mem.read16(kSprites + 24u) == 1u);

    // Now full -> returns 0
    REQUIRE(sprite_slot_alloc(c, mem));
    CHECK(c.r[0] == 0u);
}

}  // namespace
