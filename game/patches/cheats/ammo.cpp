#include "dream/runtime/memory.h"

#include "option.h"

namespace dream::mslug6::cheats {
namespace {
Players ammo{};
}

bool unlimited_ammo(unsigned player) noexcept {
    return selected(ammo, player) == Unlimited;
}

void scale_ammo_pickup(Memory& memory, std::uint32_t stack) {
    // fn_8c07d46e has already applied the character and difficulty modifiers. Both
    // pickup paths consume these locals, including a duplicate in the inactive slot.
    const int mode = selected(ammo, memory.read8(stack + 51) & 1u);
    if (mode == Original || mode == Unlimited || memory.read8(stack + 50) == 0)
        return;
    for (const auto offset : {16u, 18u}) {
        const auto gain = memory.read16(stack + offset);
        if (gain == 0 || gain >= 0x8000)  // includes the game's -1 infinite sentinel
            continue;
        const auto scaled = std::min(999u, scaled_gain(mode, gain));
        memory.write16(stack + offset, static_cast<std::uint16_t>(scaled));
    }
}

std::unique_ptr<boot::Patch> make_ammo(unsigned player) {
    return std::make_unique<Option>(ammo[player], player == 0 ? "cheat_p1_ammo" : "cheat_p2_ammo",
                                    "Ammo: 0 normal, 1 x1.5, 2 x2, 3 x3, 4 unlimited.", kSupply);
}

}  // namespace dream::mslug6::cheats
