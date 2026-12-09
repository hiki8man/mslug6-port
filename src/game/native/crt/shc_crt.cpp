#include <atomic>
#include <cstdint>
#include <limits>

#include "game/native/native.h"

namespace dream::mslug6::native {
namespace {

std::atomic<bool> g_enabled{true};

// Shared implementation for Hitachi SHC's word-aligned block copy jump tables:
//   0x8c1dd330 (even word counts: r0 in {0, 8, 16, ..., 64})
//   0x8c1dd33c (odd word counts:  r0 in {4, 12, 20, ..., 60})
// Copies r0 bytes from guest r2 to guest r1 in reverse 32-bit word order (matching the hardware
// overlap behavior), preserving r1, r2, r3, r15.
bool movstr_si_common(dream::sh4::Ctx& c, dream::Memory& m, std::uint32_t bytes,
                      bool odd) noexcept {
    if (bytes == 0) {
        c.cycles += 8;
        return true;
    }
    const std::uint32_t dst = c.r[1];
    const std::uint32_t src = c.r[2];
    const std::uint32_t words = bytes >> 2;
    // Copy from highest word down to word 0, matching L_8c1dd34e..L_8c1dd38a.
    for (std::uint32_t off = bytes; off > 0;) {
        off -= 4;
        const std::uint32_t val = m.read32(src + off);
        m.write32(dst + off, val);
    }
    // Preserve exact final r0 value from the original SH-4 register alternation:
    //   - r0 == 4 (odd): r0 was decremented to 0 and never overwritten with a loaded word.
    //   - r0 >= 8: the last load into r0 is always @(4, r2) (even or odd).
    c.r[0] = (odd && bytes == 4) ? 0u : m.read32(src + 4u);
    c.cycles += 8u + words * 2u;
    return true;
}

}  // namespace

void set_enabled(bool enabled) noexcept {
    g_enabled.store(enabled, std::memory_order_relaxed);
}

bool is_enabled() noexcept {
    return g_enabled.load(std::memory_order_relaxed);
}

bool sdivsi3(dream::sh4::Ctx& c, dream::Memory&) noexcept {
    if (!g_enabled.load(std::memory_order_relaxed) || c.r[0] == 0)
        return false;
    const auto lhs = static_cast<std::int32_t>(c.r[1]);
    const auto rhs = static_cast<std::int32_t>(c.r[0]);
    const std::int32_t q =
        (lhs == std::numeric_limits<std::int32_t>::min() && rhs == -1) ? lhs : (lhs / rhs);
    const auto uq = static_cast<std::uint32_t>(q);
    c.r[0] = uq;
    c.r[1] = uq;
    c.cycles += 80;
    return true;
}

bool udivsi3(dream::sh4::Ctx& c, dream::Memory&) noexcept {
    if (!g_enabled.load(std::memory_order_relaxed) || c.r[0] == 0)
        return false;
    const std::uint32_t q = c.r[1] / c.r[0];
    c.r[0] = q;
    c.r[1] = q;
    c.cycles += 75;
    return true;
}

bool smodsi3(dream::sh4::Ctx& c, dream::Memory&) noexcept {
    if (!g_enabled.load(std::memory_order_relaxed) || c.r[0] == 0)
        return false;
    const auto lhs = static_cast<std::int32_t>(c.r[1]);
    const auto rhs = static_cast<std::int32_t>(c.r[0]);
    const std::int32_t rem =
        (lhs == std::numeric_limits<std::int32_t>::min() && rhs == -1) ? 0 : (lhs % rhs);
    c.r[0] = static_cast<std::uint32_t>(rem);
    c.cycles += 88;
    return true;
}

bool umodsi3(dream::sh4::Ctx& c, dream::Memory&) noexcept {
    if (!g_enabled.load(std::memory_order_relaxed) || c.r[0] == 0)
        return false;
    c.r[0] = c.r[1] % c.r[0];
    c.cycles += 82;
    return true;
}

bool movstr_si_even(dream::sh4::Ctx& c, dream::Memory& m) noexcept {
    if (!g_enabled.load(std::memory_order_relaxed))
        return false;
    const std::uint32_t bytes = c.r[0];
    if (bytes > 64u || (bytes & 7u) != 0u)
        return false;
    return movstr_si_common(c, m, bytes, false);
}

bool movstr_si_odd(dream::sh4::Ctx& c, dream::Memory& m) noexcept {
    if (!g_enabled.load(std::memory_order_relaxed))
        return false;
    const std::uint32_t bytes = c.r[0];
    if (bytes > 60u || (bytes & 7u) != 4u)
        return false;
    return movstr_si_common(c, m, bytes, true);
}

}  // namespace dream::mslug6::native
