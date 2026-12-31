#pragma once

#include "dream/runtime/sh4/math/arithmetic.h"

#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__) || \
    (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#else
#error "SH-4 square root requires SSE2 or ARM64"
#endif

namespace dream::sh4::fp {

// Use the active guest rounding mode even on 32-bit x86. Library sqrt can
// round via x87, or handle denormal operands before MXCSR.DAZ applies.
inline float sqrt(float value) noexcept {
#if defined(__aarch64__) || defined(_M_ARM64)
    return arithmetic_result(vget_lane_f32(vsqrt_f32(vdup_n_f32(value)), 0));
#else
    return arithmetic_result(_mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(value))));
#endif
}

inline double sqrt(double value) noexcept {
#if defined(__aarch64__) || defined(_M_ARM64)
    return arithmetic_result(vget_lane_f64(vsqrt_f64(vdup_n_f64(value)), 0));
#else
    const auto input = _mm_set_sd(value);
    return arithmetic_result(_mm_cvtsd_f64(_mm_sqrt_sd(input, input)));
#endif
}

// Preserve the two single-precision steps. RSQRTSS is only an estimate.
inline float rsqrt(float value) noexcept {
    return div(1.0f, fp::sqrt(value));
}

}  // namespace dream::sh4::fp
