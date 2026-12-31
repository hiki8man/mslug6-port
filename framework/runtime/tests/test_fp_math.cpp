#include <bit>
#include <cstdint>
#include <initializer_list>

#include "dream/runtime/fenv.h"
#include "dream/runtime/sh4/math.h"
#include "dream/runtime/sh4/math/fmac_fma3.h"

#include "doctest.h"

namespace {
namespace fp = dream::sh4::fp;
using dream::fenv::apply;
using dream::fenv::reset_host;
using dream::fenv::Rounding;

std::uint32_t bits(float x) {
    return std::bit_cast<std::uint32_t>(x);
}

std::uint64_t bits(double x) {
    return std::bit_cast<std::uint64_t>(x);
}

#if DREAM_SH4_FMA3_AVAILABLE
// Return the bit pattern so a 32-bit x87 ABI cannot re-round an SSE result.
DREAM_SH4_FMA3_TARGET std::uint32_t hardware_fmac(float x, float y, float z) {
    return bits(fp::fmac_fma3(x, y, z));
}
#endif

TEST_CASE("SH4 FMAC startup selection follows later guest rounding and flush changes") {
    const bool enabled = fp::has_fma3();
#if DREAM_SH4_FMA3_AVAILABLE
    constexpr std::uint32_t cases[][3] = {
        {0x3a1d10ddu, 0xb9365766u, 0x2dad9721u},  // product must not round early
        {0x3f800800u, 0x3f800800u, 0x1c800000u},  // just above a halfway point
        {0x00400000u, 0x7e800000u, 0x3f800000u},  // subnormal input
        {0x00800000u, 0x3f000000u, 0u},           // subnormal result
        {0x7f7fffffu, 0x40000000u, 0xff7fffffu},  // overflow cancelled by addend
        {0x7f800000u, 0u, 0u},                    // canonical NaN
        {0x80000000u, 0x3f800000u, 0x80000000u},  // negative zero
    };
    for (auto rounding : {Rounding::Nearest, Rounding::TowardZero}) {
        for (bool flush : {false, true}) {
            apply({rounding, flush});
            CHECK(fp::has_fma3() == enabled);
            for (auto& row : cases) {
                const auto x = std::bit_cast<float>(row[0]);
                const auto y = std::bit_cast<float>(row[1]);
                const auto z = std::bit_cast<float>(row[2]);
                const auto reference = bits(fp::fmac(x, y, z));
                if (enabled)
                    CHECK(hardware_fmac(x, y, z) == reference);
            }
            reset_host();
        }
    }
#else
    CHECK_FALSE(enabled);
#endif
}

TEST_CASE("SH4 FSQRT observes guest rounding without double rounding or CRT dispatch") {
    volatile double two = 2.0;
    volatile double hard = std::bit_cast<double>(0x25849a31ee968b50ull);
    apply({Rounding::Nearest, false});
    const auto nearest = bits(fp::sqrt(two));
    const auto boundary = bits(fp::sqrt(hard));
    apply({Rounding::TowardZero, false});
    const auto truncated = bits(fp::sqrt(two));
    reset_host();
    CHECK(nearest == 0x3ff6a09e667f3bcdull);
    CHECK(boundary == 0x32b9ad248c51aa5bull);
    CHECK(truncated == 0x3ff6a09e667f3bccull);
}

TEST_CASE("SH4 FSQRT and FSRRA preserve signed zero when flushing inputs") {
    volatile float tiny = std::bit_cast<float>(1u);
    volatile float negative = std::bit_cast<float>(0x80000001u);
    volatile float ordinary = 2.0f;
    apply({Rounding::Nearest, false});
    const auto kept = bits(fp::sqrt(tiny));
    const auto inv = bits(fp::rsqrt(ordinary));
    apply({Rounding::Nearest, true});
    const auto zero = bits(fp::sqrt(tiny));
    const auto minus_zero = bits(fp::sqrt(negative));
    const auto inf = bits(fp::rsqrt(tiny));
    const auto minus_inf = bits(fp::rsqrt(negative));
    reset_host();
    CHECK(kept == 0x1a3504f3u);
    CHECK(inv == 0x3f3504f3u);
    CHECK(zero == 0);
    CHECK(minus_zero == 0x80000000u);
    CHECK(inf == 0x7f800000u);
    CHECK(minus_inf == 0xff800000u);
}

TEST_CASE("SH4 arithmetic NaN results are stable while sign operations preserve payloads") {
    volatile float x = std::bit_cast<float>(0x7fc01234u);
    volatile float y = std::bit_cast<float>(0xffc05678u);
    CHECK(bits(fp::add(x, y)) == 0xffc00000u);
    CHECK(bits(fp::mul(y, x)) == 0xffc00000u);
    CHECK(bits(fp::fmac(x, 1.0f, y)) == 0xffc00000u);
    CHECK(bits(fp::sqrt(-1.0)) == 0xfff8000000000000ull);
    CHECK_FALSE(fp::eq(x, x));
    CHECK_FALSE(fp::gt(x, y));
    CHECK(bits(fp::neg(x)) == 0xffc01234u);
    CHECK(bits(fp::abs(y)) == 0x7fc05678u);
    CHECK(fp::ftrc(x) == 0x80000000u);
    dream::sh4::Ctx c{};
    c.fr[0] = x;
    c.fr[1] = y;
    fp::fipr(c, 0, 4);
    CHECK(bits(c.fr[7]) == 0xffc00000u);
    fp::ftrv(c, 0);
    for (unsigned i = 0; i < 4; ++i) CHECK(bits(c.fr[i]) == 0xffc00000u);
}

TEST_CASE("SH4 precision conversion and FLOAT follow guest rounding, FTRC truncates") {
    volatile std::uint32_t halfway = 16777219u;
    volatile double wide = 16777219.0;
    apply({Rounding::Nearest, false});
    const auto nearest = fp::from_i32<float>(halfway);
    const auto narrowed = fp::narrow(wide);
    apply({Rounding::TowardZero, false});
    const auto truncated = fp::from_i32<float>(halfway);
    const auto narrowed_zero = fp::narrow(wide);
    reset_host();
    CHECK(nearest == 16777220.0f);
    CHECK(narrowed == nearest);
    CHECK(truncated == 16777218.0f);
    CHECK(narrowed_zero == truncated);
    CHECK(fp::from_i32<double>(0xffffffffu) == -1.0);
    CHECK(fp::widen(-1.25f) == -1.25);
    CHECK(fp::ftrc(-2.9) == 0xfffffffeu);
    CHECK(fp::ftrc(0x1p31) == 0x7fffffffu);
    CHECK(fp::ftrc(-0x1p31f) == 0x80000000u);
}

TEST_CASE("SH4 FTRC saturates both precisions at the signed boundary and handles NaN signs") {
    CHECK(fp::ftrc(0x1.fffffep30f) == 0x7fffff80u);
    CHECK(fp::ftrc(-0x1.fffffep30f) == 0x80000080u);
    CHECK(fp::ftrc(0x1p31f) == 0x7fffffffu);
    CHECK(fp::ftrc(-0x1.000002p31f) == 0x80000000u);
    CHECK(fp::ftrc(-0x1.fffffffffffffp30) == 0x80000001u);
    CHECK(fp::ftrc(-0x1p31) == 0x80000000u);
    CHECK(fp::ftrc(std::bit_cast<float>(0x7f800000u)) == 0x7fffffffu);
    CHECK(fp::ftrc(std::bit_cast<float>(0xff800000u)) == 0x80000000u);
    CHECK(fp::ftrc(std::bit_cast<float>(0x7f800001u)) == 0x80000000u);
    CHECK(fp::ftrc(std::bit_cast<double>(0x7ff0000000000000ull)) == 0x7fffffffu);
    CHECK(fp::ftrc(std::bit_cast<double>(0x7ff0000000000001ull)) == 0x80000000u);
    CHECK(fp::ftrc(std::bit_cast<double>(0xfff8000000000001ull)) == 0x80000000u);
}

// Keep each intermediate rounded to double, independent of SIMD lane order.
float scalar_dot(const float* a, const float* b) {
    volatile double sum = static_cast<double>(a[0]) * b[0];
    for (unsigned i = 1; i < 4; ++i) sum = sum + static_cast<double>(a[i]) * b[i];
    return static_cast<float>(sum);
}

TEST_CASE("SH4 FIPR and in-place FTRV preserve ordered dot products in every FPSCR mode") {
    volatile float input[] = {1.0f, -2.0f, 0.5f, 3.0f};
    constexpr float rows[4][4] = {
        {0x1p60f, -0.5f, -0x1p61f, 1.0f},  // cancellation exposes reassociation
        {1.0f, -0x1.8p-25f, 0.0f, 0.0f},   // final rounding
        {0.0f, 0.0f, 0x1p-126f, 0.0f},     // subnormal result
        {-0.0f, 0.0f, -0.0f, -0.0f},       // signed zero
    };
    for (auto rounding : {Rounding::Nearest, Rounding::TowardZero}) {
        for (bool flush : {false, true}) {
            dream::sh4::Ctx c{};
            float expected[4], dots[4];
            apply({rounding, flush});
            for (unsigned i = 0; i < 4; ++i) c.fr[12 + i] = input[i];
            for (unsigned row = 0; row < 4; ++row) {
                expected[row] = scalar_dot(c.fr + 12, rows[row]);
                for (unsigned col = 0; col < 4; ++col)
                    c.fr[4 + col] = c.xf[4 * col + row] = rows[row][col];
                fp::fipr(c, 12, 4);
                dots[row] = c.fr[7];
            }
            auto alias = c;
            const float squared = scalar_dot(alias.fr + 12, alias.fr + 12);
            fp::fipr(alias, 12, 12);
            fp::ftrv(c, 12);
            reset_host();
            CHECK(bits(alias.fr[15]) == bits(squared));
            for (unsigned i = 0; i < 4; ++i) {
                CHECK(bits(dots[i]) == bits(expected[i]));
                CHECK(bits(c.fr[12 + i]) == bits(expected[i]));
            }
        }
    }
}
}  // namespace
