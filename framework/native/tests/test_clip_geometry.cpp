#include <array>
#include <bit>
#include <cstdint>
#include <vector>

#include "dream/runtime/fenv.h"
#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "native/ninja/clip_geometry.h"

namespace {

using dream::mem::DcMemory;
using dream::native::ninja::clip_geometry;
using dream::native::ninja::Strip;
using Word = std::uint32_t;
using Packet = std::array<Word, 8>;
constexpr Word kScreen = 0x8c001000, kBuffer = 0x8c003000;
constexpr Word kContinue = 0xe0000000, kEnd = 0xf0000000;

constexpr Word bits(float f) {
    return std::bit_cast<Word>(f);
}

struct Fixture {
    DcMemory m;
    std::vector<Packet> out;
    const dream::fenv::Mode saved = dream::fenv::current();

    Fixture() {
        dream::fenv::reset_host();
        const float fields[]{4, -2, 8, 20, 0.25f, -0.5f};
        for (unsigned i = 0; i < 6; ++i) m.write32(kScreen + 4 * i, bits(fields[i]));
        m.write32(kScreen + 0x34, bits(1.5f));
    }
    ~Fixture() { dream::fenv::apply(saved); }

    void write(Strip format, unsigned i, const Packet& p) {
        const unsigned width = format == Strip::Polygon ? 4 : format == Strip::TextureEx ? 6 : 7;
        for (unsigned j = 0; j < width; ++j) {
            const unsigned field = width == 4 && j == 3 ? 6 : j + 1;
            m.write32(kBuffer + 4 * (width * (i + 1) - 1 - j), p[field]);
        }
    }
};

TEST_CASE("Near clipping reconstructs eye coordinates and truncates packed channels separately") {
    Fixture f;
    for (auto format : {Strip::Polygon, Strip::TextureEx, Strip::TextureHEx}) {
        // A is visible. B and C are behind the near plane. Both intersections
        // are halfway in eye space, but not halfway on the screen.
        const Packet a{kContinue, bits(8), bits(20), bits(0.5f), 0, 0, 0xff010203, 0x7f812345};
        const Packet b{kContinue, bits(32), bits(8),    bits(1),
                       bits(2),   bits(6),  0x00040506, 0x02020202};
        const Packet c{kContinue, bits(-16), bits(32),   bits(1),
                       bits(4),   bits(-2),  0x01030507, 0xff010203};
        f.write(format, 0, a);
        f.write(format, 1, b);
        f.write(format, 2, c);
        REQUIRE(clip_geometry(f.m, kBuffer, kScreen, format, 3, f.out));
        REQUIRE(f.out.size() == 3);
        Packet ab{kContinue, bits(16), bits(16),   0x3f2aaaab,
                  bits(1),   bits(3),  0x7f020304, 0x40411223};
        // The rounded scale is slightly above 8/3. A single FMAC yields
        // -2^-22 here, while rounding the product early would yield zero.
        Packet ca{kContinue, bits(-0x1p-22f), bits(24),   0x3f2aaaab,
                  bits(2),   bits(-1),        0x80020305, 0xbf411224};
        Packet end = a;
        end[0] = kEnd;
        if (format == Strip::Polygon) {
            ab[4] = ab[5] = 0;
            ca[4] = ca[5] = 0;
        }
        if (format != Strip::TextureHEx)
            ab[7] = ca[7] = end[7] = 0;
        CHECK(f.out[0] == ab);
        CHECK(f.out[1] == ca);
        CHECK(f.out[2] == end);
        // The same scratch can be observed again under the SH-4 default RM.
        dream::fenv::apply(dream::fenv::from_fpscr(dream::fenv::kKatanaDefaultFpscr));
        REQUIRE(clip_geometry(f.m, kBuffer, kScreen, format, 3, f.out));
        REQUIRE(f.out.size() == 3);
        CHECK(f.out[0][3] == 0x3f2aaaaa);
        CHECK(f.out[1][3] == 0x3f2aaaaa);
        CHECK(f.out[2] == end);
        dream::fenv::reset_host();
    }
}

TEST_CASE("Two visible vertices produce a quad in strip order, including the wraparound edge") {
    Fixture f;
    constexpr auto format = Strip::TextureHEx;
    const Packet a{kContinue, bits(8), bits(20), bits(0.5f), 0, 0, 0x7f812345, 0xffffffff};
    const Packet b{kContinue, bits(32), bits(8), bits(1), bits(2), bits(6), 0x01010101, 0};
    const Packet c{kEnd, bits(-4), bits(32), bits(0.5f), bits(4), bits(-2), 0x03030303, 0x05050505};
    f.write(format, 0, a);
    f.write(format, 1, b);
    f.write(format, 2, c);
    REQUIRE(clip_geometry(f.m, kBuffer, kScreen, format, 3, f.out));
    REQUIRE(f.out.size() == 4);
    const Packet ab{kContinue, bits(16), bits(16),   0x3f2aaaab,
                    bits(1),   bits(3),  0x40411223, 0x7f7f7f7f};
    const Packet bc{kContinue, bits(8), bits(24),   0x3f2aaaab,
                    bits(3),   bits(2), 0x02020202, 0x02020202};
    CHECK(f.out[0] == ab);
    CHECK(f.out[1] == bc);
    CHECK(f.out[2] == a);
    CHECK(f.out[3] == c);
}

TEST_CASE("A clipped window closes pending strips and later visible windows start cleanly") {
    Fixture f;
    constexpr auto format = Strip::Polygon;
    // ABCD remain a strip. E is outside. CDE, DEF, EFG each form their
    // own quad, then FGH is a new strip.
    for (unsigned i = 0; i < 8; ++i)
        f.write(
            format, i,
            {0, bits(static_cast<float>(i)), bits(20), bits(i == 4 ? 1.0f : 0.5f), 0, 0, i + 1, 0});
    REQUIRE(clip_geometry(f.m, kBuffer, kScreen, format, 8, f.out));
    REQUIRE(f.out.size() == 19);
    for (unsigned i = 0; i < 19; ++i)
        CHECK(f.out[i][0] == (i % 4 == 3 || i == 18 ? kEnd : kContinue));
    for (unsigned i = 0; i < 4; ++i) CHECK(f.out[i][6] == i + 1);
    for (unsigned i = 0; i < 3; ++i) CHECK(f.out[16 + i][6] == i + 6);
}

TEST_CASE("Empty clips have no rows and unsupported geometry discards any preceding strip") {
    Fixture f;
    constexpr auto format = Strip::TextureEx;
    f.m.write32(kScreen + 0x34, bits(1));
    f.out.emplace_back();
    for (unsigned i = 0; i < 3; ++i)
        f.write(format, i, {0, 0, 0, bits(i == 0 ? -1.0f : 1.0f), 0, 0, i, 0});
    REQUIRE(clip_geometry(f.m, kBuffer, kScreen, format, 3, f.out));
    CHECK(f.out.empty());
    for (unsigned i = 0; i < 3; ++i) f.write(format, i, {0, 0, 0, bits(0.5f), 0, 0, i, 0});
    f.write(format, 3, {});
    CHECK_FALSE(clip_geometry(f.m, kBuffer, kScreen, format, 4, f.out));
    CHECK(f.out.empty());
    CHECK_FALSE(clip_geometry(f.m, kBuffer, kScreen, format, 2, f.out));
    CHECK_FALSE(clip_geometry(f.m, kBuffer, kScreen, format, 0xffffffff, f.out));
    CHECK_FALSE(clip_geometry(f.m, 0x8cfffff0, kScreen, format, 3, f.out));
    CHECK_FALSE(clip_geometry(f.m, kBuffer, 0x8cfffff0, format, 3, f.out));
    f.m.write32(kScreen + 0x34, 0);
    CHECK_FALSE(clip_geometry(f.m, kBuffer, kScreen, format, 3, f.out));
}

}  // namespace
