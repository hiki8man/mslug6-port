#include "dream/runtime/fenv.h"

#include <cfenv>

#include "dream/runtime/sh4/math/fmac.h"

#if DREAM_SH4_FMA3_AVAILABLE
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

// On 32-bit x86 the generated arithmetic must use SSE2 so it observes MXCSR.
#if defined(__x86_64__) || defined(_M_X64) || (defined(__i386__) && defined(__SSE2_MATH__)) || \
    (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define DREAM_HOST_X86_SSE2 1
#include <immintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
#define DREAM_HOST_ARM64 1
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#else
#error "dream::fenv: unsupported host ISA (need x86 with SSE2 math or ARM64)"
#endif

namespace dream::fenv {
namespace {

#if defined(DREAM_HOST_X86_SSE2)
constexpr unsigned kMxcsrFtz = 1u << 15;
constexpr unsigned kMxcsrDaz = 1u << 6;
constexpr unsigned kMxcsrRc = 3u << 13;

bool matches(Mode mode) noexcept {
    constexpr unsigned flush = kMxcsrFtz | kMxcsrDaz;
    const bool toward_zero = mode.rounding == Rounding::TowardZero;
    const unsigned expected = (toward_zero ? kMxcsrRc : 0u) | (mode.flush_denormals ? flush : 0u);
    if ((_mm_getcsr() & (kMxcsrRc | flush)) != expected)
        return false;

#if defined(_MSC_VER) && defined(_M_X64)
    // The MS x64 CRT controls rounding through MXCSR only.
    return true;
#else
    // MinGW and 32-bit MSVC also maintain the x87 rounding mode. It can
    // diverge from MXCSR even when the guest hasn't changed FPSCR.
    unsigned short control;
#if defined(_MSC_VER)
    __asm { fnstcw control }
#else
    asm volatile("fnstcw %0" : "=m"(control));
#endif
    constexpr unsigned x87_rc = 3u << 10;
    return (control & x87_rc) == (toward_zero ? x87_rc : 0u);
#endif
}

void set_flush(bool on) noexcept {
    unsigned csr = _mm_getcsr();
    if (on) {
        csr |= kMxcsrFtz | kMxcsrDaz;
    } else {
        csr &= ~(kMxcsrFtz | kMxcsrDaz);
    }
    _mm_setcsr(csr);
}

bool get_flush() noexcept {
    return (_mm_getcsr() & kMxcsrFtz) != 0;
}

#elif defined(DREAM_HOST_ARM64)
constexpr std::uint64_t kFpcrFz = 1ull << 24;

std::uint64_t read_fpcr() noexcept {
#if defined(_MSC_VER)
    return static_cast<std::uint64_t>(_ReadStatusReg(ARM64_FPCR));
#else
    std::uint64_t v;
    asm volatile("mrs %0, fpcr" : "=r"(v));
    return v;
#endif
}

void write_fpcr(std::uint64_t v) noexcept {
#if defined(_MSC_VER)
    _WriteStatusReg(ARM64_FPCR, static_cast<__int64>(v));
#else
    asm volatile("msr fpcr, %0" : : "r"(v));
#endif
}

bool matches(Mode mode) noexcept {
    constexpr std::uint64_t rounding = 3ull << 22;
    const auto expected = (mode.rounding == Rounding::TowardZero ? rounding : 0ull) |
                          (mode.flush_denormals ? kFpcrFz : 0ull);
    return (read_fpcr() & (rounding | kFpcrFz)) == expected;
}

void set_flush(bool on) noexcept {
    std::uint64_t v = read_fpcr();
    v = on ? (v | kFpcrFz) : (v & ~kFpcrFz);
    write_fpcr(v);
}

bool get_flush() noexcept {
    return (read_fpcr() & kFpcrFz) != 0;
}
#endif

}  // namespace

void apply(Mode mode) noexcept {
    // Check the actual thread state, including after restores or external calls.
    // Never use the previous guest FPSCR as a cache of the host environment.
    if (matches(mode))
        return;
    std::fesetround(mode.rounding == Rounding::Nearest ? FE_TONEAREST : FE_TOWARDZERO);
    set_flush(mode.flush_denormals);
}

Mode current() noexcept {
    return Mode{std::fegetround() == FE_TOWARDZERO ? Rounding::TowardZero : Rounding::Nearest,
                get_flush()};
}

void reset_host() noexcept {
    apply(Mode{Rounding::Nearest, false});
}

}  // namespace dream::fenv

namespace dream::sh4::fp {

bool has_fma3() noexcept {
#if DREAM_SH4_FMA3_AVAILABLE
    // Many shards register before main. Keep one lazily initialized host
    // capability, independent of guest FPSCR, save states and rollback.
    static const bool available = [] {
        constexpr unsigned required = (1u << 12) | (1u << 27) | (1u << 28);  // FMA, OSXSAVE, AVX
#if defined(_MSC_VER)
        int regs[4];
        __cpuid(regs, 1);
        const unsigned ecx = static_cast<unsigned>(regs[2]);
#else
        unsigned eax, ebx, ecx, edx;
        if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx))
            return false;
#endif
        // XGETBV is safe only after OSXSAVE. The OS must save both XMM and YMM.
        if ((ecx & required) != required)
            return false;
#if defined(_MSC_VER)
        const auto xcr0 = _xgetbv(0);
#else
        unsigned xcr0, high;
        asm volatile("xgetbv" : "=a"(xcr0), "=d"(high) : "c"(0));
#endif
        return (xcr0 & 6u) == 6u;
    }();
    return available;
#else
    return false;
#endif
}

}  // namespace dream::sh4::fp
