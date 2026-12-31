#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "native/ninja/draw.h"

namespace dream::native::ninja {

// Reconstruct the near clipper's strip packets in the guest FP environment
// for comparison with actual SQ output. No guest writes, timing or dispatch.
// Each row is {marker, x, y, q, u, v, base, offset}, with unused fields
// zeroed. An empty result is valid for a fully clipped strip. On failure
// return false and discard all rows, including any completed strips.
bool clip_geometry(Memory& m, std::uint32_t scratch, std::uint32_t screen, Strip format,
                   std::uint32_t count, std::vector<std::array<std::uint32_t, 8>>& out) noexcept;

}  // namespace dream::native::ninja
