#include "option.h"

namespace dream::mslug6::cheats {
namespace {
Players protection{};
}

bool invincible(unsigned player) noexcept {
    return selected(protection, player) != 0;
}

std::unique_ptr<boot::Patch> make_invincible(unsigned player) {
    return std::make_unique<Option>(protection[player],
                                    player == 0 ? "cheat_p1_invincible" : "cheat_p2_invincible",
                                    "Prevent damage.", MenuOption::toggle(false), player == 0);
}

}  // namespace dream::mslug6::cheats
