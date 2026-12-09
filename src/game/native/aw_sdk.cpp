#include <cstdint>

#include "dream/runtime/sh4/ops.h"

#include "game/native/native.h"

namespace dream::mslug6::native {
namespace {

constexpr std::uint32_t kCrcTableAddr = 0x8ceb9f08u;

}  // namespace

// 0x8c1ddaba: Atomiswave SDK table-driven CRC32 over guest buffer r4, length uint16_t(r5).
// Uses the guest's own 256-entry lookup table at 0x8ceb9f08 so results are bit-exact even if
// the polynomial or table contents ever differ from standard IEEE 802.3.
bool aw_crc32(dream::sh4::Ctx& c, dream::Memory& m) noexcept {
    if (!is_enabled())
        return false;
    const std::uint32_t buf = c.r[4];
    const std::uint32_t len = c.r[5] & 0xFFFFu;
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::uint32_t i = 0; i < len; ++i) {
        const std::uint8_t b = m.read8(buf + i);
        const std::uint32_t idx = (crc ^ b) & 0xFFu;
        crc = m.read32(kCrcTableAddr + (idx << 2)) ^ (crc >> 8);
    }
    c.r[0] = ~crc;
    c.cycles += 21u + len * 23u;
    return true;
}

// 0x8c039f52: set SH-4 SR interrupt mask bits (bits 7..4) to (r4 & 0xF), returning the previous
// 4-bit mask in r0.
bool set_imask(dream::sh4::Ctx& c, dream::Memory&) noexcept {
    if (!is_enabled())
        return false;
    const std::uint32_t sr = dream::sh4::read_sr(c);
    const std::uint32_t prev = (sr >> 4) & 0xFu;
    dream::sh4::write_sr(c, (sr & ~0xF0u) | ((c.r[4] & 0xFu) << 4));
    c.r[0] = prev;
    c.cycles += 20u;
    return true;
}

}  // namespace dream::mslug6::native
