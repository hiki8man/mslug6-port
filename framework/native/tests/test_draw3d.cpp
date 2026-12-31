#include <bit>
#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "native/ninja/draw3d.h"
#include "native/sdk.h"

namespace {
using namespace dream::native::ninja;
using dream::mem::DcMemory;
using dream::native::timing::Path;
using dream::sh4::Ctx;

constexpr ProjectedBindings b{
    {{0x8c001000, 0x8c001004, 0x8c001008}, 0x8c00100c, 0}, 0x8c001100, 0x8c001200, 0x8c001300};
constexpr unsigned lists = 0x8c001400, header = 0x8c001500, stack = 0x8c008000;
constexpr unsigned scratch = 0x8c003000, source = 0x8c002000, queue = 0xe0005000;
constexpr unsigned start = 0x8c005000;
constexpr Path parent{20, 5, 7, 11, 2, 3, 8, 6, 1, 7, 7, 5, 8};
constexpr Path pairs{8, 15, 1, 13, 3, 1, 1, 2, 1, 4, 4}, single{8, 15, 1, 21, 1, 2, 1, 4, 4};
constexpr DrawCalls calls{Path{17, 1, 4, 1, 4, 1, 3, 3, 12}, 29, 28, 33, 34, 6};
constexpr unsigned bits(float x) {
    return std::bit_cast<unsigned>(x);
}

Ctx setup(DcMemory& m, unsigned fields, bool alpha) {
    Ctx c{};
    c.next_event = 100000;
    c.pr = 0x8c008888;
    c.r[15] = stack;
    for (unsigned i = 8; i <= 14; ++i) c.r[i] = 0x9000 + i;
    c.r[4] = source;
    c.r[5] = 3;
    c.r[6] = alpha;
    c.xf[0] = c.xf[5] = c.xf[10] = c.xf[15] = 1;
    m.write32(b.screen, bits(2));
    m.write32(b.screen + 4, bits(4));
    m.write32(b.screen + 8, bits(10));
    m.write32(b.screen + 12, bits(20));
    m.write32(b.screen + 0x30, bits(8));
    m.write32(b.screen + 0x34, bits(1));
    m.write32(b.screen + 0x70, scratch);
    m.write32(b.markers, 0xe0000000);
    m.write32(b.markers + 4, 0xf0000000);
    m.write32(b.draw.vertex.context, header);
    m.write32(b.draw.vertex.lists, lists);
    m.write32(lists + (alpha ? 8 : 0), queue);
    for (unsigned i = 0; i < 2; ++i) {
        m.set_qacr(i, 12);
        for (unsigned j = 0; j < 8; ++j) m.sq_write32(queue + 32 * i + 4 * j, 0xbad00000 + j);
    }
    for (unsigned i = 0; i < 3; ++i) {
        const auto addr = source + 4 * i * fields;
        m.write32(addr, bits(1.0f + static_cast<float>(i)));
        m.write32(addr + 4, bits(3));
        m.write32(addr + 8, bits(-2));
        for (unsigned j = 3; j < fields; ++j) m.write32(addr + j * 4, 0x7f800010 + i * 8 + j);
    }
    return c;
}

TEST_CASE("Projected strips retain pair ordering, spare SQ lanes and caller state") {
    DcMemory m;
    for (auto strip : {Strip::Polygon, Strip::TextureEx, Strip::TextureHEx}) {
        const bool poly = strip == Strip::Polygon, hex = strip == Strip::TextureHEx;
        const unsigned fields = poly ? 4 : hex ? 7 : 6;
        for (bool alpha : {false, true}) {
            auto c = setup(m, fields, alpha);
            const auto original = c;
            const auto& projection = hex ? single : pairs;
            const unsigned project = 8 + 3 * (hex ? 38 : 34) + 2 + 4;
            const unsigned color = 17 + 4 + 1 + 3 + 12;
            const unsigned head = poly ? (alpha ? 28 : 29) : (alpha ? 34 : 33);
            const unsigned total = 20 + project + 5 + (alpha ? 11 + 2 : 7) + color + 3 + head + 8 +
                                   6 * 3 + 1 + 7 * 2 + 7 + 5 + 6 + 8;
            c.next_event = total;
            Fallback why{};
            REQUIRE_FALSE(draw_3d(c, m, parent, calls, projection, b, strip, &why));
            CHECK(why == Fallback::Budget);
            c.next_event++;
            REQUIRE(draw_3d(c, m, parent, calls, projection, b, strip, &why));
            CHECK(why == Fallback::None);
            CHECK(c.cycles == total);
            CHECK(c.r[0] == b.markers + 4);
            CHECK(c.r[1] == queue + 128);
            CHECK(c.r[4] == queue + 128);
            CHECK(c.r[5] == 0);
            CHECK(c.t);
            CHECK(c.pr == original.pr);
            CHECK(c.pc == b.final_call);
            CHECK(m.read32(stack - 20) == original.pr);
            CHECK(m.read32(stack - 24) == original.r[14]);
            CHECK(m.read32(lists + (alpha ? 8 : 0)) == queue + 128);
            for (unsigned i = 8; i <= 15; ++i) CHECK(c.r[i] == original.r[i]);
            for (unsigned i = 0; i < 3; ++i) {
                const auto dst = start + 32 * (1 + i);
                CHECK(m.read32(dst) == (i == 2 ? 0xf0000000u : 0xe0000000u));
                CHECK(m.read32(dst + 4) == bits(11.0f + static_cast<float>(i)));
                CHECK(m.read32(dst + 8) == bits(26));
                CHECK(m.read32(dst + 12) == bits(0.5f));
                const auto attr = 0x7f800010 + i * 8;
                CHECK(m.read32(dst + 16) == (poly ? 0xbad00004 : attr + 3));
                CHECK(m.read32(dst + 20) == (poly ? 0xbad00005 : attr + 4));
                CHECK(m.read32(dst + 24) == attr + (poly ? 3 : 5));
                CHECK(m.read32(dst + 28) == (hex ? attr + 6 : bits(poly ? 4.0f : 20.0f)));
            }
        }
    }
}

TEST_CASE("Projected draw rejects unsafe operands before any commit") {
    DcMemory m;
    auto c = setup(m, 6, false);
    auto binding = b;
    SUBCASE("clip only the last vertex") {
        m.write32(source + 48 + 8, bits(-0.5f));
    }
    SUBCASE("unmapped second SQ") {
        m.set_qacr(1, 0);
    }
    SUBCASE("stack aliases output via a mirror") {
        c.r[15] = 0xac005020;
    }
    SUBCASE("scratch aliases a parameter") {
        m.write32(b.screen + 0x70, b.draw.vertex.lists);
    }
    SUBCASE("cursor aliases output") {
        m.write32(lists, 0xe0001400);
    }
    SUBCASE("unreviewed marker") {
        m.write32(b.markers + 4, 0);
    }
    SUBCASE("oversized strip") {
        c.r[5] = 129;
    }
    SUBCASE("unreviewed precision") {
        c.fpscr |= dream::sh4::FPSCR_PR;
    }
    SUBCASE("insufficient whole-call budget") {
        c.next_event = 220;
    }
    const auto old = c;
    unsigned char memory[0x8000];
    std::memcpy(memory, m.ram(), sizeof memory);
    CHECK_FALSE(draw_3d(c, m, parent, calls, pairs, binding, Strip::TextureEx));
    CHECK(std::memcmp(memory, m.ram(), sizeof memory) == 0);
    CHECK(std::memcmp(&old, &c, sizeof c) == 0);
}

}  // namespace
