// Included only by translation units with hardware FMAC bodies.
#pragma once

#include "dream/runtime/sh4/math/fmac.h"

// The resume table takes this wrapper's address, but ordinary guest calls
// can dispatch directly to the selected body even at -O1.
#if defined(__GNUC__) || defined(__clang__)
#define DREAM_SH4_FMAC_INLINE __attribute__((always_inline)) inline
#elif defined(_MSC_VER)
#define DREAM_SH4_FMAC_INLINE __forceinline
#else
#define DREAM_SH4_FMAC_INLINE inline
#endif

#if DREAM_SH4_FMA3_AVAILABLE
// Use the scalar intrinsic's underlying builtin where available. Parsing
// immintrin.h in every affected partition can dominate small builds.
#if defined(__clang__)
#if __has_builtin(__builtin_elementwise_fma)
#define DREAM_FMA3_ELEMENTWISE 1
#endif
#endif
#if defined(__GNUC__) && !defined(__clang__)
#include <xmmintrin.h>
#elif !defined(DREAM_FMA3_ELEMENTWISE)
#include <immintrin.h>
#endif

namespace dream::sh4::fp {

// Only a DREAM_SH4_FMA3_TARGET body selected by has_fma3() may call this.
// Keep the result in the caller's SSE domain even with a 32-bit x87 return ABI.
#if defined(__GNUC__) || defined(__clang__)
DREAM_SH4_FMA3_TARGET
#endif
DREAM_SH4_FMAC_INLINE float fmac_fma3(float fr0, float frm, float frn) noexcept {
#if defined(DREAM_FMA3_ELEMENTWISE)
    return arithmetic_result(__builtin_elementwise_fma(fr0, frm, frn));
#elif defined(__GNUC__) && !defined(__clang__)
    const __m128 result =
        __builtin_ia32_vfmaddss3(_mm_set_ss(fr0), _mm_set_ss(frm), _mm_set_ss(frn));
    return arithmetic_result(_mm_cvtss_f32(result));
#else
    const __m128 result = _mm_fmadd_ss(_mm_set_ss(fr0), _mm_set_ss(frm), _mm_set_ss(frn));
    return arithmetic_result(_mm_cvtss_f32(result));
#endif
}
#undef DREAM_FMA3_ELEMENTWISE

}  // namespace dream::sh4::fp
#endif
