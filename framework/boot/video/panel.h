#pragma once

#include <array>
#include <cstdint>

#include "dream/render/window.h"
#include "dream/runtime/maple/maple.h"

namespace dream::boot {

// Both window modes use the same cabinet wiring. Service and Test are
// system controls, added separately by the offline cabinet.
struct PanelButtons {
    std::uint16_t buttons = 0;
    bool coin = false;

    maple::ControllerState controller() const {
        maple::ControllerState pad{};
        pad.buttons = static_cast<std::uint16_t>(~buttons);
        return pad;
    }
};

inline PanelButtons read_panel(const render::Window& window, render::ArcadeAction first,
                               bool pressed = false) {
    using render::ArcadeAction;
    constexpr std::array bits{maple::kUp, maple::kDown, maple::kLeft, maple::kRight,
                              maple::kA,  maple::kB,    maple::kC,    maple::kX,
                              maple::kY,  maple::kZ,    maple::kStart};
    const auto read = [&](unsigned offset) {
        auto action = static_cast<ArcadeAction>(static_cast<unsigned>(first) + offset);
        return pressed ? window.arcade_pressed(action) : window.arcade_held(action);
    };
    PanelButtons panel;
    for (unsigned i = 0; i < bits.size(); ++i)
        if (read(i))
            panel.buttons |= bits[i];
    panel.coin = read(static_cast<unsigned>(bits.size()));
    return panel;
}

}  // namespace dream::boot
