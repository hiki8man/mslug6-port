#include "option.h"

namespace dream::mslug6::cheats {
namespace {
Players grenades{};
}

bool unlimited_grenades(unsigned player) noexcept {
    return selected(grenades, player) == Unlimited;
}

std::uint32_t add_grenades(unsigned player, std::uint32_t current, std::uint32_t gain) noexcept {
    const int mode = selected(grenades, player);
    if (mode == Original || mode == Unlimited || gain == 0 || gain > 0x7fff)
        return current + gain;
    // Clamp before the guest's signed byte store. Otherwise e.g. 90 + 3 * 20 wraps.
    return std::min(99u, current + scaled_gain(mode, gain));
}

std::unique_ptr<boot::Patch> make_grenades(unsigned player) {
    return std::make_unique<Option>(
        grenades[player], player == 0 ? "cheat_p1_grenades" : "cheat_p2_grenades",
        "Grenades: 0 normal, 1 x1.5, 2 x2, 3 x3, 4 unlimited.", kSupply);
}

}  // namespace dream::mslug6::cheats
