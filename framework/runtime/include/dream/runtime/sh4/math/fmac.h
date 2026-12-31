#pragma once

#include <bit>
#include <cstdint>

#include "dream/runtime/fenv.h"
#include "dream/runtime/sh4/math/arithmetic.h"

#if (defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)) && \
    !defined(_M_ARM64EC)
#define DREAM_SH4_FMA3_AVAILABLE 1
#else
#define DREAM_SH4_FMA3_AVAILABLE 0
#endif

// Only the specialized translated bodies may use AVX. MSVC emits explicit
// intrinsics even when compiling the rest of the translation unit for SSE2.
#if DREAM_SH4_FMA3_AVAILABLE && (defined(__GNUC__) || defined(__clang__))
#define DREAM_SH4_FMA3_TARGET __attribute__((target("avx,fma")))
#elif DREAM_SH4_FMA3_AVAILABLE && defined(_MSC_VER)
#define DREAM_SH4_FMA3_TARGET __declspec(noinline)
#else
#define DREAM_SH4_FMA3_TARGET
#endif

namespace dream::sh4::fp {

// Query once while registering the translated entry points, never per instruction.
bool has_fma3() noexcept;

// Single-rounding software path for the interpreter and baseline translated code.
inline float fmac(float fr0, float frm, float frn) noexcept {
    // MinGW's fmaf can round the product early. The MSVC software fallback
    // can disagree with FMA3 on denormals when FPSCR.DN is set. Use the same
    // arithmetic on both paths, with the guest rounding and flush modes.
    // A binary32 product is exact in binary64. Truncating twice is safe, but
    // nearest can round the sum onto a binary32 midpoint from either side.
    const double product = static_cast<double>(fr0) * frm;
    const double addend = frn;
    double sum = product + addend;
    const auto bits = std::bit_cast<std::uint64_t>(sum);
    constexpr auto half = std::uint64_t{1} << 28;  // 52 - 23 - 1
    const auto magnitude = bits & 0x7fffffffffffffffull;
    constexpr auto min_normal = std::bit_cast<std::uint64_t>(0x1p-126);
    if (((bits & (2 * half - 1)) == half || magnitude < min_normal) &&
        magnitude < 0x7ff0000000000000ull && fenv::current().rounding == fenv::Rounding::Nearest) {
        // TwoSum recovers the lost low bits. Move one double ULP toward the
        // exact sum before narrowing. Subnormal floats have wider tie spacing.
        const double b = sum - product;
        const double error = (product - (sum - b)) + (addend - b);
        if (error != 0) {
            const bool same_sign = ((bits ^ std::bit_cast<std::uint64_t>(error)) >> 63) == 0;
            sum = std::bit_cast<double>(same_sign ? bits + 1 : bits - 1);
        }
    }
    return arithmetic_result(static_cast<float>(sum));
}

}  // namespace dream::sh4::fp
