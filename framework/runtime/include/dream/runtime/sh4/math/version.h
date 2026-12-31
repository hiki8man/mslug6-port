#pragma once

#include <cstdint>

namespace dream::sh4::fp {

// Bump when guest-visible SH-4 math results change. Keep this identical
// across backends, compilers and host architectures with the same semantics.
inline constexpr std::uint32_t kMathVersion = 1;

}  // namespace dream::sh4::fp
