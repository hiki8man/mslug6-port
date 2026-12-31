#pragma once

#include <cstdint>

#include "dream/runtime/sh4/math/version.h"

namespace dream::sh4 {

// Bump for guest-visible timing changes in either AOT or interpretation.
// Revision zero denotes the older instruction-count model.
inline constexpr std::uint32_t kTimingVersion = 1;

// Shared by the external core query and the existing netplay mode word.
// Bits 0..7 are reserved for per-host mode flags in the latter.
static_assert(fp::kMathVersion > 0 && fp::kMathVersion <= 0xffffu);
static_assert(kTimingVersion > 0 && kTimingVersion <= 0xffu);
inline constexpr std::uint32_t kExecutionVersion = (fp::kMathVersion << 16) | (kTimingVersion << 8);

}  // namespace dream::sh4
