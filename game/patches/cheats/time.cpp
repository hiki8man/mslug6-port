#include "option.h"

namespace dream::mslug6::cheats {
namespace {
Selection frozen{};
}

bool freeze_time() noexcept {
    return frozen.load(std::memory_order_relaxed) != 0;
}

std::unique_ptr<boot::Patch> make_time() {
    return std::make_unique<Option>(frozen, "cheat_time", "Freeze the shared mission timer.",
                                    MenuOption::toggle(false));
}

}  // namespace dream::mslug6::cheats
