#include "dream/runtime/system.h"

#include "game/patches/registry.h"
#include "patches/patch.h"

namespace dream::mslug6::patches {
namespace {

class DebugMenu final : public boot::Patch {
public:
    DebugMenu()
        : Patch({"debug_menu", "patch.debug_menu",
                 "Enable the built-in debug menu (0x8c38693c = 0xFF).",
                 MenuOption::toggle(false)}) {}

    bool configure(int value, const boot::PatchOptions& options) override {
        const bool enabled = value != 0;
        enabled_ = enabled && options.game_id == "mslug6" && options.atomiswave;
        return enabled_;
    }

    void on_guest_vblank(System& sys) override {
        if (!enabled_)
            return;

        // ax3001's built-in debug flag at 0x8c38693c (cleared to 0 by fn_8c059b74 at boot;
        // set to 0xFF to unlock the game's built-in debug menu / debug features).
        constexpr std::uint32_t kDebugFlag = 0x8c38693cu;
        if (sys.memory.read8(kDebugFlag) != 0xffu)
            sys.memory.write8(kDebugFlag, 0xffu);
    }

private:
    bool enabled_ = false;
};

}  // namespace

std::unique_ptr<boot::Patch> make_debug_menu_patch() {
    return std::make_unique<DebugMenu>();
}

}  // namespace dream::mslug6::patches
