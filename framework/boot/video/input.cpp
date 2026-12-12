#include "boot/boot_video.h"

#ifdef DREAM_WITH_RENDERER
#include <fstream>
#include <iterator>

namespace dream::boot {
void Live::read_controls(dream::maple::ControllerState& pad1, dream::maple::ControllerState& pad2,
                         bool& coin1, bool& coin2) const {
    using dream::render::ArcadeAction;
    auto read_player = [&](ArcadeAction base, bool include_sys) {
        const auto u = static_cast<unsigned>(base);
        const auto held_a = [&](unsigned off) {
            return window.arcade_held(static_cast<ArcadeAction>(u + off));
        };
        std::uint16_t held = 0;
        if (held_a(0))
            held |= dream::maple::kUp;
        if (held_a(1))
            held |= dream::maple::kDown;
        if (held_a(2))
            held |= dream::maple::kLeft;
        if (held_a(3))
            held |= dream::maple::kRight;
        if (held_a(4))
            held |= dream::maple::kA;
        if (held_a(5))
            held |= dream::maple::kB;
        if (held_a(6))
            held |= dream::maple::kC;
        if (held_a(7))
            held |= dream::maple::kX;
        if (held_a(8))
            held |= dream::maple::kY;
        if (held_a(9))
            held |= dream::maple::kZ;
        if (held_a(10))
            held |= dream::maple::kStart;
        if (include_sys) {
            if (window.arcade_held(ArcadeAction::SysService))
                held |= static_cast<std::uint16_t>(1u << 14);
            if (window.arcade_held(ArcadeAction::SysTest))
                held |= static_cast<std::uint16_t>(1u << 15);
        }
        dream::maple::ControllerState st{};
        st.buttons = static_cast<std::uint16_t>(0xFFFFu & ~held);
        return st;
    };
    pad1 = read_player(ArcadeAction::P1Up, true);
    pad2 = read_player(ArcadeAction::P2Up, false);
    coin1 = window.arcade_held(ArcadeAction::P1Coin);
    coin2 = window.arcade_held(ArcadeAction::P2Coin);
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
