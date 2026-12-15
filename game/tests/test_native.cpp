#include <cstdint>
#include <cstring>
#include <limits>

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/sh4/ops.h"

#include "doctest.h"
#include "game/audio/sources.h"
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

TEST_CASE("native: set_imask, deref_u32, obj_mask_check, sprite_list_push_front") {
    NativeGuard guard(true);
    DcMemory mem;
    Ctx c{};

    // set_imask
    dream::sh4::write_sr(c, 0x40000050u);  // imask = 5
    c.r[4] = 15u;
    REQUIRE(set_imask(c, mem));
    CHECK(c.r[0] == 5u);
    CHECK(((dream::sh4::read_sr(c) >> 4) & 0xFu) == 15u);

    // deref_u32
    mem.write32(0x8c140000u, 0xCAFEBABEu);
    c.r[4] = 0x8c140000u;
    REQUIRE(deref_u32(c, mem));
    CHECK(c.r[0] == 0xCAFEBABEu);

    // obj_mask_check
    c.r[4] = 0x00000599u;
    REQUIRE(obj_mask_check(c, mem));
    CHECK(c.r[0] == 1u);
    c.r[4] = 0x00001600u;
    REQUIRE(obj_mask_check(c, mem));
    CHECK(c.r[0] == 1u);
    c.r[4] = 0x00000900u;
    REQUIRE(obj_mask_check(c, mem));
    CHECK(c.r[0] == 0u);

    // sprite_list_push_front (empty then non-empty)
    constexpr std::uint32_t kHead = 0x8c141000u;
    constexpr std::uint32_t kTail = 0x8c141004u;
    constexpr std::uint32_t kNode1 = 0x8c142000u;
    constexpr std::uint32_t kNode2 = 0x8c142020u;
    mem.write32(kHead, 0u);
    mem.write32(kTail, 0u);
    c.r[4] = kHead;
    c.r[5] = kTail;
    c.r[6] = kNode1;
    REQUIRE(sprite_list_push_front(c, mem));
    CHECK(mem.read32(kHead) == kNode1);
    CHECK(mem.read32(kTail) == kNode1);

    c.r[4] = kHead;
    c.r[5] = kTail;
    c.r[6] = kNode2;
    REQUIRE(sprite_list_push_front(c, mem));
    CHECK(mem.read32(kHead) == kNode2);
    CHECK(mem.read32(kTail) == kNode1);
    CHECK(mem.read32(kNode2 + 8u) == kNode1);
    CHECK(mem.read32(kNode1 + 4u) == kNode2);
}

TEST_CASE("native: sprite_radix_sort is stable and orders by 16-bit key") {
    NativeGuard guard(true);
    DcMemory mem;
    constexpr std::uint32_t kTable = 0x8c3869d8u;
    constexpr std::uint32_t kListA = 0x8c3ba9d8u;
    constexpr std::uint32_t kCount = 0x8c3bb9deu;

    // 5 sprites with duplicate keys to verify stability:
    // idx 0 -> key 0x0201, idx 1 -> key 0x00FF, idx 2 -> key 0x0201, idx 3 -> key 0x0100, idx 4 ->
    // key 0x0002
    const std::uint16_t keys[5] = {0x0201u, 0x00FFu, 0x0201u, 0x0100u, 0x0002u};
    for (std::uint16_t i = 0; i < 5; ++i) {
        mem.write16(kTable + static_cast<std::uint32_t>(i) * 104u, keys[i]);
        mem.write16(kListA + static_cast<std::uint32_t>(i) * 2u, i);
    }
    mem.write16(kCount, 5u);

    Ctx c{};
    REQUIRE(sprite_radix_sort(c, mem));
    // Expected order by key: idx 4 (0x0002), idx 1 (0x00FF), idx 3 (0x0100), idx 0 (0x0201), idx 2
    // (0x0201)
    CHECK(mem.read16(kListA + 0u) == 4u);
    CHECK(mem.read16(kListA + 2u) == 1u);
    CHECK(mem.read16(kListA + 4u) == 3u);
    CHECK(mem.read16(kListA + 6u) == 0u);
    CHECK(mem.read16(kListA + 8u) == 2u);
}

TEST_CASE("native: map_obj_hit_check matches coordinates and logs hit") {
    NativeGuard guard(true);
    DcMemory mem;
    // Set scale_k = 1.0f at 0x8c0cdd2c, step = 10, inner_count = 3, cam = (0, 0), bias = (0, 0)
    mem.write32(0x8c0cdd2cu, dream::sh4::f2u(1.0f));
    mem.write32(0x8c408adcu, 10u);
    mem.write32(0x8c408ad8u, 3u);
    mem.write32(0x8c406988u, 0u);
    mem.write32(0x8c40698cu, 0u);
    mem.write32(0x8c4069acu + 4u, dream::sh4::f2u(0.0f));  // layer 1 bias_x
    mem.write32(0x8c4069b8u + 4u, dream::sh4::f2u(0.0f));  // layer 1 bias_y
    mem.write32(0x8c406d18u, 0u);

    // Entry 0: active (1), x=100, y=-50 (so -y = 50), layer=1
    mem.write32(0x8c408658u + 0u, 1u);
    mem.write32(0x8c408658u + 4u, 100u);
    mem.write32(0x8c408658u + 8u, static_cast<std::uint32_t>(-50));
    mem.write32(0x8c408658u + 12u, 1u);
    // Entry 1: terminator (-1)
    mem.write32(0x8c408658u + 16u, 0xFFFFFFFFu);

    constexpr std::uint32_t kOutFlag = 0x8c150000u;
    constexpr std::uint32_t kStack = 0x8c150100u;
    mem.write32(kOutFlag, 0u);
    // For k=2: dx_off=20 -> sx=(100+20)*2 = 240; sy=50*2 = 100
    mem.write32(kStack, 100u);

    Ctx c{};
    c.r[4] = 1u;        // layer
    c.r[5] = 0x777u;    // tag
    c.r[6] = kOutFlag;  // out_flag_ptr
    c.r[7] = 240u;      // target_x
    c.r[15] = kStack;   // target_y at *r15
    REQUIRE(map_obj_hit_check(c, mem));
    CHECK(mem.read32(kOutFlag) == 0xFFFFFFFFu);
    CHECK(mem.read32(0x8c408658u) == 0u);
    CHECK(mem.read32(0x8c406d18u) == 1u);
    CHECK(mem.read32(0x8c406d1cu) == 0x777u);
    CHECK(mem.read32(0x8c406e3cu) == 0u);
}

TEST_CASE("native: bitmask_slot_find and cb_dispatch_noop") {
    NativeGuard guard(true);
    DcMemory mem;
    Ctx c{};

    // cb_dispatch_noop: fast-paths 0x8c03eb40, falls back otherwise
    mem.write32(0x8c370a04u, 0x8c03eb40u);
    c.r[4] = 0u;
    c.r[0] = 123u;
    REQUIRE(cb_dispatch_noop(c, mem));
    CHECK(c.r[0] == 0u);

    mem.write32(0x8c370a04u + 8u, 0x8c012345u);
    c.r[4] = 1u;
    CHECK(!cb_dispatch_noop(c, mem));

    // bitmask_slot_find: clears bits in 0x8c372758 and returns lowest 0-bit
    mem.write32(0x8c372740u, 8u);
    mem.write32(0x8c37274cu, 0x0Fu);  // bits 0..3 busy, bit 4 free
    mem.write32(0x8c372758u, 0x04u);  // clear bit 2
    mem.write32(0x8c373950u, 0u);
    REQUIRE(bitmask_slot_find(c, mem));
    CHECK(c.r[0] == 2u);
    CHECK(mem.read32(0x8c37274cu) == 0x0Bu);
    CHECK(mem.read32(0x8c372758u) == 0u);

    // All busy in fn_8c0213fe with noop callback at slot 7 -> returns -1 and advances to next_event
    mem.write32(0x8c370a04u + (7u << 3), 0x8c03eb40u);
    mem.write32(0x8c37274cu, 0xFFu);
    c.pr = 0x8c021588u;
    c.cycles = 1000u;
    c.next_event = 50000u;
    REQUIRE(bitmask_slot_find(c, mem));
    CHECK(c.r[0] == 0xFFFFFFFFu);
    CHECK(c.cycles == 50000u);
}

TEST_CASE("audio: both ADX players and the current one-shot bank route independently") {
    using dream::AudioGroup;
    using dream::mslug6::audio_sources;
    DcMemory mem;
    CHECK(audio_sources(mem).group_for(0) == AudioGroup::Effects);
    mem.write32(0x8ce1cb68u, 0x8c001000u);
    mem.write32(0x8ce1cb6cu, 0x8c002000u);
    for (auto p : {0x8c001000u, 0x8c002000u}) {
        mem.write32(p + 0x0c, p + 0x100);
        mem.write32(p + 0x138, p + 0x200);
        mem.write32(p + 0x238, p & 0xffff);
        mem.write32(p + 0x23c, (p & 0xffff) + 256);
    }
    // Shared bank, prisoner line at index 2, with a high address bit.
    constexpr unsigned record = 0x8c37c2a4, base = 0x0081e000;
    mem.write32(record, 0x42534f53);
    mem.write32(record + 8, base - 0x00800000);
    mem.write32(record + 12, 0x120000);
    mem.write32(base, 0x42534f53);
    mem.write32(base + 8, 0x30000);
    mem.write32(base + 12, 112);
    mem.write32(base + 24, 0x250);
    mem.write32(base + 0x250, 0x50534f53);
    mem.write32(base + 0x254, 0x32000101);
    const auto initial = audio_sources(mem);
    CHECK(initial.group_for(0x1100) == AudioGroup::Music);
    CHECK(initial.group_for(0x2000) == AudioGroup::Voice);
    CHECK(initial.group_for(0x31200) == AudioGroup::Voice);
    CHECK(initial.group_for(0x31000) == AudioGroup::Effects);
    mem.write32(0x8c002008u, 0x8c003000u);
    mem.write32(0x8c003010u, 0x57f5);
    mem.write32(base + 24, 0xfffffffe);
    const auto changed = audio_sources(mem);
    CHECK(changed.group_for(0x2000) == AudioGroup::Effects);
    CHECK(changed.group_for(0x31200) == AudioGroup::Effects);
    mem.write32(0x8ce1cb68u, 0x8cfffffcu);
    CHECK(audio_sources(mem).group_for(0x1100) == AudioGroup::Effects);
}

}  // namespace
