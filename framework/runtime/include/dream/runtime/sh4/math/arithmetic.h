#pragma once

#include <bit>
#include <cstdint>
#include <limits>

namespace dream::sh4::fp {

// Strict MSVC builds can call _fdclass / _dclass for each std::isnan.
// All NaNs have a magnitude encoding above infinity in binary32/binary64.
inline bool is_nan(float x) noexcept {
    return (std::bit_cast<std::uint32_t>(x) & 0x7fffffffu) > 0x7f800000u;
}
inline bool is_nan(double x) noexcept {
    return (std::bit_cast<std::uint64_t>(x) & 0x7fffffffffffffffull) > 0x7ff0000000000000ull;
}

// The guest rounding and denormal modes are installed by write_fpscr. Keep
// scalar operations inline, with contraction off in every translation unit.
// Arithmetic NaN selection can depend on operand allocation (even on SSE2).
// Use one invalid-result pattern for checkpoints. Never apply it to bit moves,
// sign changes or the register file itself.
template <typename T>
inline T arithmetic_result(T value) noexcept {
    if (is_nan(value)) [[unlikely]]
        return -std::numeric_limits<T>::quiet_NaN();
    return value;
}

template <typename T>
inline T add(T a, T b) noexcept {
    return arithmetic_result(a + b);
}
template <typename T>
inline T sub(T a, T b) noexcept {
    return arithmetic_result(a - b);
}
template <typename T>
inline T mul(T a, T b) noexcept {
    return arithmetic_result(a * b);
}
template <typename T>
inline T div(T a, T b) noexcept {
    return arithmetic_result(a / b);
}
template <typename T>
inline bool eq(T a, T b) noexcept {
    return a == b;
}
template <typename T>
inline bool gt(T a, T b) noexcept {
    return a > b;
}

// The sign is in the same FR word for single precision and for a DR pair.
inline float abs(float word) noexcept {
    return std::bit_cast<float>(std::bit_cast<std::uint32_t>(word) & 0x7fffffffu);
}
inline float neg(float word) noexcept {
    return std::bit_cast<float>(std::bit_cast<std::uint32_t>(word) ^ 0x80000000u);
}

}  // namespace dream::sh4::fp
