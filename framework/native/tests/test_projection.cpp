#include <bit>
#include <cstdint>
#include <cstring>

#include "dream/runtime/fenv.h"
#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/sh4/ctx.h"

#include "doctest.h"
#include "native/ninja/projection.h"

namespace {

using dream::mem::DcMemory;
using dream::native::ninja::Fallback;
using dream::native::ninja::Strip;
using dream::native::ninja::detail::apply_projection;
using dream::native::ninja::detail::prepare_projection;
using dream::native::ninja::detail::Projection;
using dream::native::timing::Path;
using dream::sh4::Ctx;

constexpr unsigned kScreen = 0x8c001100;
constexpr unsigned kData = 0x8c002000;
constexpr unsigned kTemp = 0x8c004000;
constexpr unsigned kStack = 0x8c008000;
constexpr unsigned kMarker = 0x7f812345;
// Distinct artificial charges expose accidental inclusion of early exits.
constexpr Path kPairs{2, 3, 71, 5, 7, 11, 73, 13, 17, 19, 79};
constexpr Path kSingle{2, 3, 71, 5, 73, 13, 17, 19, 79};

constexpr unsigned bits(float f) {
    return std::bit_cast<unsigned>(f);
}

Ctx setup(DcMemory& m, unsigned stride, unsigned count) {
    Ctx c{};
    c.cycles = 50;
    c.next_event = 100000;
    c.r[3] = 100;
    c.r[4] = kData;
    c.r[5] = count;
    c.r[15] = kStack;
    c.xf[0] = 2.0f;
    c.xf[5] = 4.0f;
    c.xf[10] = 1.0f;
    c.xf[12] = 3.0f;
    c.xf[13] = 6.0f;
    c.xf[15] = 2.0f;
    c.fr[8] = -8.0f;
    c.fr[11] = -11.0f;
    c.fr[12] = -12.0f;
    c.fr[13] = -13.0f;
    m.write32(kScreen, bits(2.0f));
    m.write32(kScreen + 4, bits(-3.0f));
    m.write32(kScreen + 8, bits(100.0f));
    m.write32(kScreen + 12, bits(50.0f));
    m.write32(kScreen + 0x30, bits(4.0f));
    m.write32(kScreen + 0x34, bits(1.0f));
    for (unsigned i = 0; i < count; ++i) {
        const auto v = kData + stride * i;
        m.write32(v, bits(static_cast<float>(i + 1)));
        m.write32(v + 4, bits(-1.0f));
        m.write32(v + 8, bits(-4.0f));
        if (stride > 16) {
            m.write32(v + 12, 0x80000000);
            m.write32(v + 16, bits(0.75f));
        }
        m.write32(v + (stride == 16 ? 12 : 20), kMarker + i);
        if (stride == 28)
            m.write32(v + 24, 0xff000000u + i);
    }
    m.write32(kTemp - 4, kMarker);
    m.write32(kTemp + count * stride, kMarker);
    m.write32(kStack - 4, kMarker);
    m.write32(kStack - 8, kMarker);
    return c;
}

TEST_CASE("Projection preserves SDK scratch order, FP bit patterns and stack saves") {
    DcMemory m;
    for (auto layout : {Strip::Polygon, Strip::TextureEx, Strip::TextureHEx}) {
        const bool poly = layout == Strip::Polygon;
        const bool hex = layout == Strip::TextureHEx;
        const unsigned stride = poly ? 16 : hex ? 28 : 24;
        for (const auto count : {3u, 4u, 12u, Projection::capacity}) {
            auto c = setup(m, stride, count);
            const auto before = c;
            Projection p;
            const auto cost = 2 + count * (3 + 5 + (hex ? 0 : 7 + 11) + 13) + (count - 1) * 17 + 19;
            REQUIRE(prepare_projection(p, c, m, hex ? kSingle : kPairs, layout, kScreen, kTemp,
                                       kStack) == Fallback::None);
            CHECK(std::memcmp(&before, &c, sizeof c) == 0);
            CHECK(p.cycles == cost);
            CHECK(p.stride == stride);
            CHECK(p.count == count);
            apply_projection(c, m, p);
            for (unsigned i = 0; i < count; ++i) {
                auto v = kTemp + stride * i;
                if (hex) {
                    CHECK(m.read32(v) == 0xff000000u + i);
                    v += 4;
                }
                CHECK(m.read32(v) == kMarker + i);
                if (!poly) {
                    CHECK(m.read32(v + 4) == bits(0.75f));
                    CHECK(m.read32(v + 8) == 0x80000000);
                    v += 8;
                }
                CHECK(m.read32(v + 4) == bits(0.5f));
                CHECK(m.read32(v + 8) == bits(47.0f));
                CHECK(m.read32(v + 12) == bits(static_cast<float>(105 + 2 * i)));
            }
            CHECK(m.read32(kTemp - 4) == kMarker);
            CHECK(m.read32(kTemp + count * stride) == kMarker);
            CHECK(m.read32(kStack - 4) == (poly ? kMarker : bits(-13.0f)));
            CHECK(m.read32(kStack - 8) == (poly ? kMarker : bits(-12.0f)));
            CHECK(c.r[0] == 0);
            CHECK(c.r[1] == kScreen + 0x34);
            CHECK(c.r[3] == (hex ? 0xff000000u + count - 1 : 100));
            CHECK(c.r[4] == kData + stride * count);
            CHECK(c.r[5] == 0);
            CHECK(c.r[6] == kTemp + stride * (count + 1));
            CHECK(c.r[15] == kStack);
            CHECK(c.t == 1);
            CHECK(c.cycles == before.cycles + cost);
            CHECK(c.fr[0] == 47.0f);
            CHECK(c.fr[1] == static_cast<float>(103 + 2 * count));
            CHECK(bits(c.fr[2]) == (poly ? kMarker + count - 1 : 0x80000000u));
            CHECK(c.fr[3] == 0.5f);
            CHECK(bits(c.fr[4]) == (poly ? bits(2.0f) : kMarker + count - 1));
            CHECK(c.fr[5] == (poly ? -3.0f : 0.75f));
            CHECK(c.fr[6] == 100.0f);
            CHECK(c.fr[7] == 50.0f);
            CHECK(c.fr[8] == (poly ? -8.0f : 2.0f));
            CHECK(bits(c.fr[9]) == (poly ? kMarker + count - 1 : bits(-3.0f)));
            CHECK(bits(c.fr[10]) == (poly ? bits(1.0f) : 0x80000000u));
            CHECK(c.fr[11] == (poly ? 4.0f : -11.0f));
            CHECK(c.fr[12] == -12.0f);
            CHECK(c.fr[13] == -13.0f);
        }
    }
}

TEST_CASE("Projection uses guest rounding for the perspective divide") {
    namespace fp = dream::fenv;
    const auto previous = fp::current();
    DcMemory m;
    for (const unsigned mode : {0u, 1u}) {
        auto c = setup(m, 24, 4);
        c.xf[15] = 1.0f;
        c.fpscr = mode;
        m.write32(kData + 8, bits(-3.0f));
        Projection p;
        fp::apply(fp::from_fpscr(mode));
        const auto result =
            prepare_projection(p, c, m, kPairs, Strip::TextureEx, kScreen, kTemp, kStack);
        fp::apply(previous);
        REQUIRE(result == Fallback::None);
        CHECK(p.words[0][3] == (mode ? 0x3eaaaaaau : 0x3eaaaaabu));
    }
}

TEST_CASE("Projection fallbacks leave guest CPU, stack and scratch untouched") {
    DcMemory m;
    auto c = setup(m, 24, 4);
    Projection p;
    for (unsigned i = 0; i < 24; ++i) m.write32(kTemp + i * 4, kMarker + i);
    const auto check = [&](Fallback expected, unsigned scratch, unsigned sp, const Path& path) {
        const auto saved = c;
        CHECK(prepare_projection(p, c, m, path, Strip::TextureEx, kScreen, scratch, sp) ==
              expected);
        CHECK(std::memcmp(&saved, &c, sizeof c) == 0);
        CHECK(m.read32(kStack - 4) == kMarker);
        CHECK(m.read32(kStack - 8) == kMarker);
        for (unsigned i = 0; i < 24; ++i) CHECK(m.read32(kTemp + i * 4) == kMarker + i);
    };
    for (auto z : {bits(-5.0f), bits(-1.0f), bits(0.0f), 0x7fc00001u}) {
        m.write32(kData + 3 * 24 + 8, z);
        check(Fallback::Arguments, kTemp, kStack, kPairs);
    }
    m.write32(kData + 3 * 24 + 8, bits(-4.0f));
    check(Fallback::Destination, kData ^ 0x20000000, kStack, kPairs);
    check(Fallback::Destination, kTemp, kTemp + 8, kPairs);
    check(Fallback::Destination, 0x8cfffffc, kStack, kPairs);
    check(Fallback::Arguments, kTemp, kStack, kSingle);
    c.r[5] = Projection::capacity + 1;
    check(Fallback::Arguments, kTemp, kStack, kPairs);
    c.r[5] = 4;
    c.fpscr = dream::sh4::FPSCR_SZ;
    check(Fallback::Arguments, kTemp, kStack, kPairs);
    c.fpscr = dream::sh4::FPSCR_PR;
    check(Fallback::Arguments, kTemp, kStack, kPairs);
    c.fpscr = 0;
    c.next_event = c.cycles + 2 + 4 * (3 + 5 + 7 + 11 + 13) + 3 * 17 + 19;
    check(Fallback::Budget, kTemp, kStack, kPairs);
}

}  // namespace
