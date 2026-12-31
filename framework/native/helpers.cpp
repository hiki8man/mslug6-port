#include "native/helpers.h"

#include <cstdint>
#include <limits>

#include "dream/runtime/sdk.h"
#include "dream/runtime/sh4/ops.h"

namespace dream::native {
namespace {

// Copies r0 bytes from guest r2 to guest r1 in reverse 32-bit word order (matching the hardware
// overlap behavior), preserving r1, r2, r3, r15.
bool movstr_si_common(sh4::Ctx& c, Memory& m, std::uint32_t bytes, bool odd) noexcept {
    if (bytes == 0) {
        c.cycles += 8;
        return true;
    }
    const std::uint32_t dst = c.r[1];
    const std::uint32_t src = c.r[2];
    const std::uint32_t words = bytes >> 2;
    // Copy from highest word down to word 0.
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

bool sdivsi3(sh4::Ctx& c, Memory&) noexcept {
    const sdk::Attempt attempt(sdk::Module::Helpers);
    if (!sdk::enabled(sdk::Module::Helpers) || c.r[0] == 0)
        return false;
    const auto lhs = static_cast<std::int32_t>(c.r[1]);
    const auto rhs = static_cast<std::int32_t>(c.r[0]);
    const std::int32_t q =
        (lhs == std::numeric_limits<std::int32_t>::min() && rhs == -1) ? lhs : (lhs / rhs);
    const auto uq = static_cast<std::uint32_t>(q);
    c.r[0] = uq;
    c.r[1] = uq;
    c.cycles += 80;
    return attempt.finish(true);
}

bool udivsi3(sh4::Ctx& c, Memory&) noexcept {
    const sdk::Attempt attempt(sdk::Module::Helpers);
    if (!sdk::enabled(sdk::Module::Helpers) || c.r[0] == 0)
        return false;
    const std::uint32_t q = c.r[1] / c.r[0];
    c.r[0] = q;
    c.r[1] = q;
    c.cycles += 75;
    return attempt.finish(true);
}

bool smodsi3(sh4::Ctx& c, Memory&) noexcept {
    const sdk::Attempt attempt(sdk::Module::Helpers);
    if (!sdk::enabled(sdk::Module::Helpers) || c.r[0] == 0)
        return false;
    const auto lhs = static_cast<std::int32_t>(c.r[1]);
    const auto rhs = static_cast<std::int32_t>(c.r[0]);
    const std::int32_t rem =
        (lhs == std::numeric_limits<std::int32_t>::min() && rhs == -1) ? 0 : (lhs % rhs);
    c.r[0] = static_cast<std::uint32_t>(rem);
    c.cycles += 88;
    return attempt.finish(true);
}

bool umodsi3(sh4::Ctx& c, Memory&) noexcept {
    const sdk::Attempt attempt(sdk::Module::Helpers);
    if (!sdk::enabled(sdk::Module::Helpers) || c.r[0] == 0)
        return false;
    c.r[0] = c.r[1] % c.r[0];
    c.cycles += 82;
    return attempt.finish(true);
}

bool movstr_si_even(sh4::Ctx& c, Memory& m) noexcept {
    const sdk::Attempt attempt(sdk::Module::Helpers);
    if (!sdk::enabled(sdk::Module::Helpers))
        return false;
    const std::uint32_t bytes = c.r[0];
    if (bytes > 64u || (bytes & 7u) != 0u)
        return false;
    return attempt.finish(movstr_si_common(c, m, bytes, false));
}

bool movstr_si_odd(sh4::Ctx& c, Memory& m) noexcept {
    const sdk::Attempt attempt(sdk::Module::Helpers);
    if (!sdk::enabled(sdk::Module::Helpers))
        return false;
    const std::uint32_t bytes = c.r[0];
    if (bytes > 60u || (bytes & 7u) != 4u)
        return false;
    return attempt.finish(movstr_si_common(c, m, bytes, true));
}

// Set SH-4 SR interrupt mask bits (bits 7..4) to (r4 & 0xF), returning the previous
// 4-bit mask in r0.
bool set_imask(sh4::Ctx& c, Memory&) noexcept {
    const sdk::Attempt attempt(sdk::Module::Helpers);
    if (!sdk::enabled(sdk::Module::Helpers))
        return false;
    const std::uint32_t sr = sh4::read_sr(c);
    const std::uint32_t prev = (sr >> 4) & 0xFu;
    sh4::write_sr(c, (sr & ~0xF0u) | ((c.r[4] & 0xFu) << 4));
    c.r[0] = prev;
    c.cycles += 20u;
    return attempt.finish(true);
}

// Word getter `return *reinterpret_cast<uint32_t*>(r4)`.
bool deref_u32(sh4::Ctx& c, Memory& m) noexcept {
    const sdk::Attempt attempt(sdk::Module::Helpers);
    if (!sdk::enabled(sdk::Module::Helpers))
        return false;
    c.r[0] = m.read32(c.r[4]);
    c.cycles += 2u;
    return attempt.finish(true);
}

bool aw_crc32(sh4::Ctx& c, Memory& m, std::uint32_t table) noexcept {
    const sdk::Attempt attempt(sdk::Module::Helpers);
    if (!sdk::enabled(sdk::Module::Helpers))
        return false;
    const std::uint32_t buf = c.r[4];
    const std::uint32_t len = c.r[5] & 0xFFFFu;
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::uint32_t i = 0; i < len; ++i) {
        const std::uint8_t b = m.read8(buf + i);
        const std::uint32_t idx = (crc ^ b) & 0xFFu;
        crc = m.read32(table + (idx << 2)) ^ (crc >> 8);
    }
    c.r[0] = ~crc;
    c.cycles += 21u + len * 23u;
    return attempt.finish(true);
}

}  // namespace dream::native
