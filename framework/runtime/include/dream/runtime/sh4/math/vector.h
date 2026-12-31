#pragma once

#include <bit>
#include <limits>

#include "dream/runtime/sh4/ctx.h"
#include "dream/runtime/sh4/math/arithmetic.h"

#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__) || \
    (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#endif

namespace dream::sh4 {

// FSCA: FPUL holds an angle as a 16.16 fixed fraction of a turn in its low 16 bits. The result is
// a table lookup (fsca.cpp) using the hardware-captured coefficients Flycast ships, not sin/cos:
// the real unit is a table too, and computing live under the guest's rounding mode gave
// sin(quarter turn) = 0x3F7FFFFF where hardware and the oracle give exactly 1.0.
namespace detail {
struct SinCos {
    float s, c;
};
const SinCos* fsca_table() noexcept;
}  // namespace detail

namespace fp {

inline void fsca(Ctx& c, unsigned n) noexcept {
    const detail::SinCos& e = detail::fsca_table()[c.fpul & 0xFFFFu];
    c.fr[n] = e.s;
    c.fr[n + 1] = e.c;
}

// FIPR FVm,FVn: FR[n+3] = dot(FV[m], FV[n]). Products are exact in double (24+24 significand
// bits), the sum is accumulated in double left to right and rounded to single once: this is the
// reference (Flycast) evaluation and it is contraction-proof, since an FMA of an exact product
// equals the separate multiply and add.
inline void fipr(Ctx& c, unsigned m, unsigned n) noexcept {
    const float* a = &c.fr[n];
    const float* b = &c.fr[m];
#if defined(__x86_64__) || defined(_M_X64)
    // On x64 load each pair directly. Only the products are independent:
    // horizontal pairwise sums would change rounding after cancellation.
    const auto pair = [](const float* p) {
        return _mm_cvtps_pd(_mm_castsi128_ps(_mm_loadu_si64(p)));
    };
    const __m128d lo = _mm_mul_pd(pair(a), pair(b));
    const __m128d hi = _mm_mul_pd(pair(a + 2), pair(b + 2));
    __m128d sum = _mm_add_sd(lo, _mm_unpackhi_pd(lo, lo));
    sum = _mm_add_sd(sum, hi);
    sum = _mm_add_sd(sum, _mm_unpackhi_pd(hi, hi));
    c.fr[n + 3] = arithmetic_result(_mm_cvtss_f32(_mm_cvtsd_ss(_mm_setzero_ps(), sum)));
#else
    double d = static_cast<double>(a[0]) * b[0];
    d += static_cast<double>(a[1]) * b[1];
    d += static_cast<double>(a[2]) * b[2];
    d += static_cast<double>(a[3]) * b[3];
    c.fr[n + 3] = arithmetic_result(static_cast<float>(d));
#endif
}

// FTRV XMTRX,FVn: FV[n] = XMTRX * FV[n], XMTRX being the back bank as a 4x4 column-major matrix.
// Each row uses the same left-to-right double accumulation as FIPR.
inline void ftrv(Ctx& c, unsigned n) noexcept {
    float* v = &c.fr[n];
    const float* xm = c.xf;
#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__) || \
    (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    // Process rows 0/1 and 2/3 in parallel. Delay the in-place write until all
    // four input components have been consumed.
    const __m128 first = _mm_loadu_ps(xm);
    const __m128d x = _mm_set1_pd(v[0]);
    __m128d lo = _mm_mul_pd(_mm_cvtps_pd(first), x);
    __m128d hi = _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(first, first)), x);
    const auto add_column = [&](unsigned j) {
        const __m128 col = _mm_loadu_ps(xm + 4 * j);
        const __m128d scalar = _mm_set1_pd(v[j]);
        lo = _mm_add_pd(lo, _mm_mul_pd(_mm_cvtps_pd(col), scalar));
        hi = _mm_add_pd(hi, _mm_mul_pd(_mm_cvtps_pd(_mm_movehl_ps(col, col)), scalar));
    };
    add_column(1);
    add_column(2);
    add_column(3);

    // Apply arithmetic_result to the four lanes without changing signed zeros.
    const __m128 result = _mm_movelh_ps(_mm_cvtpd_ps(lo), _mm_cvtpd_ps(hi));
    const __m128i bits = _mm_castps_si128(result);
    const __m128i magnitude = _mm_and_si128(bits, _mm_set1_epi32(0x7fffffff));
    const __m128i nan = _mm_cmpgt_epi32(magnitude, _mm_set1_epi32(0x7f800000));
    const __m128i canonical =
        _mm_set1_epi32(std::bit_cast<int>(-std::numeric_limits<float>::quiet_NaN()));
    const __m128i clean = _mm_or_si128(_mm_and_si128(nan, canonical), _mm_andnot_si128(nan, bits));
    _mm_storeu_ps(v, _mm_castsi128_ps(clean));
#else
    const float x = v[0], y = v[1], z = v[2], w = v[3];
    double r[4];
    for (unsigned i = 0; i < 4; ++i) {
        r[i] = static_cast<double>(xm[i]) * x + static_cast<double>(xm[i + 4]) * y +
               static_cast<double>(xm[i + 8]) * z + static_cast<double>(xm[i + 12]) * w;
    }
    for (unsigned i = 0; i < 4; ++i) c.fr[n + i] = arithmetic_result(static_cast<float>(r[i]));
#endif
}

}  // namespace fp
}  // namespace dream::sh4
