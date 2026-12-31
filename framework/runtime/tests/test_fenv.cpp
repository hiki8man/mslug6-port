#include <bit>
#include <cfenv>
#include <cstring>

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
#include <immintrin.h>
#endif

#include "dream/runtime/fenv.h"
#include "dream/runtime/sh4/ops.h"

#include "doctest.h"

namespace {

// Operands go through volatile so the compiler cannot fold the arithmetic at build time under the
// build machine's default rounding; the point is to observe the host control register at run time.
float divide(float a, float b) {
    volatile float va = a, vb = b;
    return va / vb;
}

std::uint32_t bits(float f) {
    std::uint32_t u;
    std::memcpy(&u, &f, sizeof u);
    return u;
}

}  // namespace

TEST_CASE("fpscr decoding") {
    using namespace dream::fenv;
    CHECK(from_fpscr(kKatanaDefaultFpscr) == Mode{Rounding::TowardZero, true});
    CHECK(from_fpscr(0) == Mode{Rounding::Nearest, false});
    CHECK(from_fpscr(0x00040000) == Mode{Rounding::Nearest, true});
    CHECK(from_fpscr(0x3) == Mode{Rounding::TowardZero, false});  // reserved RM maps to toward-zero
}

TEST_CASE("rounding mode changes 1/3 in the last bit") {
    using namespace dream::fenv;
    apply(Mode{Rounding::Nearest, false});
    const std::uint32_t nearest = bits(divide(1.0f, 3.0f));
    apply(Mode{Rounding::TowardZero, false});
    const std::uint32_t toward_zero = bits(divide(1.0f, 3.0f));
    reset_host();
    CHECK(nearest == 0x3EAAAAABu);
    CHECK(toward_zero == 0x3EAAAAAAu);
}

TEST_CASE("denormal flushing") {
    using namespace dream::fenv;
    volatile float tiny = 1e-40f;  // a denormal
    volatile float one = 1.0f;

    apply(Mode{Rounding::Nearest, false});
    const float kept = tiny * one;
    apply(Mode{Rounding::Nearest, true});
    const float flushed = tiny * one;
    reset_host();

    CHECK(kept != 0.0f);
    CHECK(flushed == 0.0f);
}

TEST_CASE("current() reads back what apply() set") {
    using namespace dream::fenv;
    apply(Mode{Rounding::TowardZero, true});
    CHECK(current() == Mode{Rounding::TowardZero, true});
    apply(Mode{Rounding::Nearest, false});
    CHECK(current() == Mode{Rounding::Nearest, false});
    reset_host();
}

TEST_CASE("an unchanged FPSCR still repairs a foreign host mode") {
    using namespace dream;
    sh4::Ctx ctx{};
    sh4::write_fpscr(ctx, 0);
    const auto changed = std::fesetround(FE_UPWARD);
    sh4::write_fpscr(ctx, 0);
    const auto restored = std::fegetround();
    fenv::reset_host();
    CHECK(changed == 0);
    CHECK(restored == FE_TONEAREST);
}

TEST_CASE("identical host modes still allow SH4 floating-point bank changes") {
    using namespace dream;
    sh4::Ctx ctx{};
    ctx.fr[0] = 1.0f;
    ctx.xf[0] = 2.0f;
    sh4::write_fpscr(ctx, fenv::kKatanaDefaultFpscr);
    const auto bank = ctx.fpscr | sh4::FPSCR_FR;
    sh4::write_fpscr(ctx, bank);
    CHECK(ctx.fr[0] == 2.0f);
    CHECK(ctx.xf[0] == 1.0f);
    sh4::write_fpscr(ctx, bank);
    CHECK(ctx.fr[0] == 2.0f);
    sh4::write_fpscr(ctx, fenv::kKatanaDefaultFpscr);
    fenv::reset_host();
    CHECK(ctx.fr[0] == 1.0f);
    CHECK(ctx.xf[0] == 2.0f);
}

#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
TEST_CASE("apply repairs independent MXCSR changes on the calling thread") {
    using namespace dream::fenv;
    for (auto mode : {Mode{Rounding::Nearest, false}, Mode{Rounding::TowardZero, true}}) {
        for (unsigned bit : {1u << 6, 1u << 15, 1u << 13, 1u << 14}) {
            apply(mode);
            const unsigned before = _mm_getcsr();
            _mm_setcsr(before ^ bit);
            apply(mode);
            const unsigned after = _mm_getcsr();
            reset_host();
            CHECK((after & bit) == (before & bit));
        }
    }
}

#if !defined(_MSC_VER) || defined(_M_IX86)
namespace {
unsigned short read_x87_control() {
    unsigned short control;
#if defined(_MSC_VER)
    __asm { fnstcw control }
#else
    asm volatile("fnstcw %0" : "=m"(control));
#endif
    return control;
}

void write_x87_control(unsigned short control) {
#if defined(_MSC_VER)
    __asm { fldcw control }
#else
    asm volatile("fldcw %0" : : "m"(control));
#endif
}
}  // namespace

TEST_CASE("apply repairs independent x87 rounding changes") {
    using namespace dream::fenv;
    reset_host();
    const auto original = read_x87_control();
    write_x87_control(static_cast<unsigned short>(original | (3u << 10)));
    apply(Mode{Rounding::Nearest, false});
    const auto restored = read_x87_control();
    write_x87_control(original);
    CHECK((restored & (3u << 10)) == 0);
}
#endif
#endif

TEST_CASE("SH4 FMAC keeps cancellation bits and rounds a near tie only once") {
    using namespace dream::fenv;
    using dream::sh4::fmac;
    volatile float x = 0x1.001p0f;  // x*x = 1 + 2^-11 + 2^-24, a binary32 midpoint
    volatile float tiny = 0x1p-70f;
    apply(Mode{Rounding::Nearest, false});
    const auto cancel = bits(fmac(x, x, -0x1.002p0f));
    const auto high = bits(fmac(x, x, tiny));
    const auto low = bits(fmac(x, x, -tiny));
    const auto negative = bits(fmac(-x, x, -tiny));
    apply(Mode{Rounding::TowardZero, false});
    const auto truncate = bits(fmac(x, x, tiny));
    reset_host();
    CHECK(cancel == bits(0x1p-24f));
    CHECK(high == 0x3f801001u);
    CHECK(low == 0x3f801000u);
    CHECK(negative == 0xbf801001u);
    CHECK(truncate == 0x3f801000u);
}

TEST_CASE("SH4 FMAC rounds once under both guest rounding modes") {
    using namespace dream::fenv;
    using dream::sh4::fmac;
    volatile float x = std::bit_cast<float>(0x3a1d10ddu);
    volatile float y = std::bit_cast<float>(0xb9365766u);
    volatile float z = std::bit_cast<float>(0x2dad9721u);
    apply(Mode{Rounding::Nearest, true});
    const auto nearest = bits(fmac(x, y, z));
    apply(Mode{Rounding::TowardZero, true});
    const auto truncate = bits(fmac(x, y, z));
    reset_host();
    CHECK(nearest == 0xb3dfb45fu);
    CHECK(truncate == 0xb3dfb45fu);
}

TEST_CASE("SH4 FMAC observes FPSCR.DN for both operands and results") {
    using namespace dream::fenv;
    using dream::sh4::fmac;
    volatile float tiny = std::bit_cast<float>(0x00400000u);
    volatile float normal = 0x1p-126f;
    for (auto rounding : {Rounding::Nearest, Rounding::TowardZero}) {
        apply(Mode{rounding, false});
        const auto input = bits(fmac(tiny, 0x1p126f, 1.0f));
        const auto addend = bits(fmac(normal, 1.0f, tiny));
        const auto result = bits(fmac(normal, 0.5f, 0.0f));
        apply(Mode{rounding, true});
        const auto flushed_input = bits(fmac(tiny, 0x1p126f, 1.0f));
        const auto flushed_addend = bits(fmac(normal, 1.0f, tiny));
        const auto flushed_result = bits(fmac(normal, 0.5f, 0.0f));
        reset_host();
        CHECK(input == 0x3fc00000u);
        CHECK(addend == 0x00c00000u);
        CHECK(result == 0x00400000u);
        CHECK(flushed_input == 0x3f800000u);
        CHECK(flushed_addend == 0x00800000u);
        CHECK(flushed_result == 0u);
    }
}
