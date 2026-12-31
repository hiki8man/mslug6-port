#pragma once

#include <bit>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace dream::sh4::fp {

// FLOAT takes the signed contents of FPUL, independent of its unsigned storage type.
template <typename T>
inline T from_i32(std::uint32_t fpul) noexcept {
    return static_cast<T>(std::bit_cast<std::int32_t>(fpul));
}

// FTRC always truncates toward zero. Saturate before casting to avoid undefined
// host conversions outside the signed range, including for NaN and infinity.
template <typename T>
inline std::uint32_t ftrc(T value) noexcept {
    using Bits = std::conditional_t<sizeof(T) == 4, std::uint32_t, std::uint64_t>;
    constexpr Bits magnitude = std::numeric_limits<Bits>::max() >> 1;
    constexpr Bits limit = std::bit_cast<Bits>(T{0x1p31});
    constexpr Bits infinity = std::bit_cast<Bits>(std::numeric_limits<T>::infinity());
    const Bits bits = std::bit_cast<Bits>(value);
    if ((bits & magnitude) < limit) [[likely]]
        return static_cast<std::uint32_t>(static_cast<std::int32_t>(value));
    // Only positive overflow through +Inf saturates high. Both NaN signs and
    // all negative encodings (including exactly -2^31) compare above +Inf.
    return bits <= infinity ? 0x7fffffffu : 0x80000000u;
}

inline double widen(float value) noexcept {
    return static_cast<double>(value);
}
inline float narrow(double value) noexcept {
    return static_cast<float>(value);
}

}  // namespace dream::sh4::fp
