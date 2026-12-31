#include <bit>
#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "native/ninja/clip.h"

namespace {
using namespace dream::native::ninja;
using dream::mem::DcMemory;
using dream::native::timing::Path;
using dream::sh4::Ctx;

constexpr unsigned screen = 0x8c000400, src = 0x8c002000, stack = 0x8c008000;
constexpr Path polygon{39, 37, 2, 7, 1, 5, 1, 6, 1, 0}, texture{39, 37, 2, 7, 1, 5, 1, 6, 2, 2};

Ctx setup(DcMemory& m, unsigned stride, unsigned count) {
    Ctx c{};
    c.pr = 0x8c001234;
    c.next_event = 100000;
    for (unsigned i = 0; i < 16; ++i) {
        c.r[i] = 100 + i;
        c.fr[i] = static_cast<float>(i);
    }
    c.r[4] = src;
    c.r[5] = count;
    c.r[6] = 0xe0001020;
    c.r[15] = stack;
    m.write32(screen + 0x34, 0x3f800000);
    m.write32(stack - 44, 0x1357);
    for (unsigned i = 1; i <= count; ++i)
        m.write32(src + i * stride - 12, i == 1 ? 0xff800000 : 0xbf800000);
    return c;
}

TEST_CASE("Non-visible clip preserves the precommitted header, spills and loop timing") {
    DcMemory m;
    for (const auto fmt : {Strip::Polygon, Strip::TextureEx, Strip::TextureHEx}) {
        const bool poly = fmt == Strip::Polygon;
        const auto stride = poly ? 16u : fmt == Strip::TextureEx ? 24u : 28u;
        const auto& path = poly ? polygon : texture;
        for (const unsigned count : {3u, 4u, 5u, 128u}) {
            auto c = setup(m, stride, count);
            const auto before = c;
            const unsigned cycles = 39 + (count - 2) * 41 + (poly ? count - 3 : (count - 2) * 2);
            for (const auto end : {cycles - 1, cycles}) {
                c.next_event = end;
                const auto snapshot = c;
                Fallback why{};
                CHECK_FALSE(clip_3d(c, m, path, screen, fmt, &why));
                CHECK(why == Fallback::Budget);
                CHECK(std::memcmp(&snapshot, &c, sizeof c) == 0);
                CHECK(m.read32(stack - 44) == 0x1357);
            }
            c.next_event = cycles + 1;
            REQUIRE(clip_3d(c, m, path, screen, fmt));
            CHECK(c.cycles == cycles);
            CHECK(c.t);
            CHECK(c.r[0] == before.r[6]);
            CHECK(c.r[1] == before.r[1]);
            CHECK(c.r[2] == count);
            CHECK(c.r[3] == src + stride * count);
            CHECK(c.r[4] == 1);
            for (unsigned i = 5; i < 16; ++i) CHECK(c.r[i] == before.r[i]);
            CHECK(c.fr[2] == -1.f);
            CHECK(c.fr[3] == 0.f);
            CHECK(std::bit_cast<unsigned>(c.fr[4]) == (count == 3 ? 0xff800000u : 0xbf800000u));
            CHECK(c.fr[15] == before.fr[15]);
            CHECK(c.pr == before.pr);
            for (unsigned i = 1; i <= 7; ++i) CHECK(m.read32(stack - 4 * i) == before.r[15 - i]);
            CHECK(m.read32(stack - 32) == std::bit_cast<unsigned>(before.fr[15]));
            CHECK(m.read32(stack - 36) == before.pr);
            CHECK(m.read32(stack - 40) == count);
            CHECK(m.read32(stack - 44) == src + count * stride);
        }
    }
}

TEST_CASE("Near-plane equality rejects with positive charges, visible points stay on AOT") {
    DcMemory m;
    for (const auto q : {0u, 0x80000000u, 0x3f800000u, 0x3f800001u, 0x3f7fffffu, 0x7fc00001u}) {
        auto c = setup(m, 24, 3);
        for (unsigned i = 0; i < 3; ++i) m.write32(src + 12 + 24 * i, q);
        const bool rejected = q != 0x3f7fffffu && q != 0x7fc00001u;
        CHECK(clip_3d(c, m, texture, screen, Strip::TextureEx) == rejected);
        CHECK(c.cycles == (rejected ? ((q & 0x7fffffffu) ? 96u : 82u) : 0u));
        if (!rejected)
            CHECK(m.read32(stack - 44) == 0x1357);
    }
}

TEST_CASE("Clip rejects aliased stack mirrors and unsupported bindings before any write") {
    DcMemory m;
    for (unsigned trial = 0; trial < 6; ++trial) {
        auto c = setup(m, 24, 4);
        if (trial == 0)
            c.r[15] = src + 0x20000000 + 44;
        if (trial == 1)
            c.r[15] = screen + 44;
        if (trial == 2)
            c.r[6] += 4;
        if (trial == 3)
            c.r[5] = 129;
        if (trial == 4)
            c.fpscr |= dream::sh4::FPSCR_SZ;
        if (trial == 5)
            c.r[4] = 0x8cfffffc;
        const auto before = c;
        CHECK_FALSE(clip_3d(c, m, texture, screen, Strip::TextureEx));
        CHECK(std::memcmp(&before, &c, sizeof c) == 0);
        CHECK(m.read32(stack - 44) == 0x1357);
    }
}
}  // namespace
