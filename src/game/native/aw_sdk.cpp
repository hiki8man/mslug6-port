#include <cstdint>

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

}  // namespace dream::mslug6::native
