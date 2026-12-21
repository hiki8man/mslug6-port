#pragma once

#include <array>
#include <string>
#include <vector>

#include "dream/render/arcade_input.h"

namespace dream::input {

class DeviceManager;

// Compiled on rebind. Only the selected profile for each seat is sampled.
class InputMapper {
public:
    void configure(const render::ArcadeInputMap& map);
    bool menu_key(int scan, bool menu_open) const;
    void update(const DeviceManager& devices, const bool* keys, bool blocked, bool menu_open,
                bool menu_press = false);
    bool player_active(unsigned slot) const { return slot < 2 && active_[slot]; }
    bool held(render::ArcadeAction a) const { return held_[static_cast<unsigned>(a)]; }
    bool pressed(render::ArcadeAction a) const { return pressed_[static_cast<unsigned>(a)]; }

private:
    using Actions = std::array<bool, render::kArcadeActionCount>;
    struct Rule {
        int scan = 0;
        render::Binding pad;
        unsigned slot = 0;
        unsigned action = 0;
        unsigned mask = 0;
        void apply(Actions& out) const;
    };
    std::vector<Rule> rules_;
    std::array<std::string, 3> selected_{};
    std::array<std::uint32_t, 3> instance_{};
    Actions held_{}, pressed_{}, wait_release_{};
    std::array<bool, 2> active_{};
    bool rearm_ = true;
};

}  // namespace dream::input
