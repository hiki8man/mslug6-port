#pragma once

#include <array>

#include "aw/aw_rom_board.h"

namespace dream::mslug6 {

struct ChipSpec : aw::CartChip {
    std::uint32_t expected_crc;
};

inline constexpr std::array<ChipSpec, 5> kCartChips{{
    {{"ax3001p01.fmem1", 0x00000000u, 0x0800000u}, 0xAF67DBCEu},
    {{"ax3001m01.mrom1", 0x02000000u, 0x2000000u}, 0xE56417EEu},
    {{"ax3002m01.mrom2", 0x04000000u, 0x2000000u}, 0x1BE3BBC1u},
    {{"ax3003m01.mrom3", 0x06000000u, 0x2000000u}, 0x4FE37370u},
    {{"ax3004m01.mrom4", 0x0A000000u, 0x2000000u}, 0x2F4C4C6Fu},
}};

inline constexpr auto kCartLayout = [] {
    std::array<aw::CartChip, kCartChips.size()> layout{};
    for (std::size_t i = 0; i < layout.size(); ++i) layout[i] = kCartChips[i];
    return layout;
}();

}  // namespace dream::mslug6
