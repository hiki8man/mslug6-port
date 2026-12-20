#include "boot/boot_video.h"

#ifdef DREAM_WITH_RENDERER
#include <fstream>
#include <iterator>

#include "boot/video/panel.h"

namespace dream::boot {
void Live::read_controls(dream::maple::ControllerState& pad1, dream::maple::ControllerState& pad2,
                         bool& coin1, bool& coin2) const {
    using dream::render::ArcadeAction;
    auto one = read_panel(window, ArcadeAction::P1Up);
    const auto two = read_panel(window, ArcadeAction::P2Up);
    if (window.arcade_held(ArcadeAction::SysService))
        one.buttons |= static_cast<std::uint16_t>(1u << 14);
    if (window.arcade_held(ArcadeAction::SysTest))
        one.buttons |= static_cast<std::uint16_t>(1u << 15);
    pad1 = one.controller();
    pad2 = two.controller();
    coin1 = one.coin;
    coin2 = two.coin;
}

void Live::load_arcade_input() {
    auto map = dream::render::ArcadeInputMap::defaults();
    if (!bindings_path.empty()) {
        std::ifstream in(bindings_path, std::ios::binary);
        if (in) {
            std::string text((std::istreambuf_iterator<char>(in)), {});
            map = dream::render::ArcadeInputMap::from_text(text);
        }
    }
    window.set_arcade_input(map);
    imgui.sync_arcade_input(map);
}

void Live::save_arcade_input() {
    if (bindings_path.empty())
        return;
    std::ofstream out(bindings_path, std::ios::binary | std::ios::trunc);
    if (out)
        out << window.arcade_input().to_text();
}

}  // namespace dream::boot
#endif
