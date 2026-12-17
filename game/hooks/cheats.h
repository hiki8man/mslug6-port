#pragma once

#include <cstdint>

namespace dream {
class Memory;
}

namespace dream::mslug6::cheats {

// All player indices passed by ax3001 are zero-based.
bool freeze_time() noexcept;
bool invincible(unsigned player) noexcept;
bool hold_rush(Memory& memory, std::uint32_t player_data);
bool unlimited_ammo(unsigned player) noexcept;
void scale_ammo_pickup(Memory& memory, std::uint32_t stack);
bool unlimited_grenades(unsigned player) noexcept;
std::uint32_t add_grenades(unsigned player, std::uint32_t current, std::uint32_t gain) noexcept;

}  // namespace dream::mslug6::cheats
