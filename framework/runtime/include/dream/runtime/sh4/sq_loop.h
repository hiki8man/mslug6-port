#pragma once

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/ctx.h"

namespace dream::sh4 {

// Keep the concrete memory type and its diagnostics on the host side of the AOT boundary.
bool fill_sq_pair(Memory& m, std::uint32_t src, std::uint32_t dst, std::uint32_t& last) noexcept;

template <unsigned Src, unsigned Dst, unsigned Tmp, unsigned Count>
bool try_sq_loop(Ctx& c, Memory& m) noexcept {
    static_assert(Src < 16 && Dst < 16 && Tmp < 16 && Count < 16);
    static_assert(Src != Dst && Src != Tmp && Src != Count && Dst != Tmp && Dst != Count &&
                  Tmp != Count);
    // Exactly the matched 16 iterations, including 15 taken branches. If a deadline
    // could intervene, execute the original loop and all its resume points instead.
    constexpr unsigned cost = 16 * 6 + 15;
    if (c.r[Count] != 16 || c.next_event <= c.cycles || c.next_event - c.cycles <= cost ||
        !fill_sq_pair(m, c.r[Src], c.r[Dst], c.r[Tmp]))
        return false;
    c.r[Src] += 64;
    c.r[Dst] += 64;
    c.r[Count] = 0;
    c.t = 0;
    c.cycles += cost;
    return true;
}

}  // namespace dream::sh4
