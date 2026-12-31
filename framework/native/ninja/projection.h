#pragma once

#include <cstdint>

#include "native/ninja/draw.h"

namespace dream::native::ninja::detail {

// Stage the unclipped projection before committing any part of a compound
// draw. Each row holds stride / 4 words in the SDK's scratch RAM order.
// Longer strips, clipped points and unsupported FP modes stay in the guest.
struct Projection {
    static constexpr unsigned capacity = 128;
    std::uint64_t cycles;
    std::uint32_t count, scratch, stride;
    std::uint32_t words[capacity][7];
    std::uint32_t screen, sp;
    float fr[12];
};

// r4/r5 are the original strip address/count. sp is the value at the point
// calculation call, after the enclosing draw's stack saves. The caller checks
// aliases with its own saves, SQ output, state and cursor, and budgets the
// whole operation including out.cycles before apply_projection.
Fallback prepare_projection(Projection& out, const sh4::Ctx& c, Memory& m, const timing::Path& path,
                            Strip format, std::uint32_t screen, std::uint32_t scratch,
                            std::uint32_t sp) noexcept;
void apply_projection(sh4::Ctx& c, Memory& m, const Projection& p) noexcept;

}  // namespace dream::native::ninja::detail
