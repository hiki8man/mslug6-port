#include "dream/runtime/memory.h"

#include "option.h"

namespace dream::mslug6::cheats {
namespace {
Players rush{};
constexpr std::array kModes{"cheat.original", "cheat.hold", "cheat.full"};
}  // namespace

bool hold_rush(Memory& memory, std::uint32_t player_data) {
    const int mode = selected(rush, memory.read8(player_data + 1));
    if (mode == 2) {
        // Same threshold and countdown as the game's Rush activation at 0x8c07cabe.
        if (memory.read16(player_data + 0x6c) != 16384)
            memory.write16(player_data + 0x6c, 16384);
        if (memory.read16(player_data + 0x6e) != 150)
            memory.write16(player_data + 0x6e, 150);
    }
    return mode != 0;
}

std::unique_ptr<boot::Patch> make_rush(unsigned player) {
    return std::make_unique<Option>(rush[player], player == 0 ? "cheat_p1_rush" : "cheat_p2_rush",
                                    "Rush gauge: 0 normal, 1 hold, 2 full.",
                                    MenuOption::choice(kModes));
}

}  // namespace dream::mslug6::cheats
