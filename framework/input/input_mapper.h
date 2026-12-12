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
    bool held(render::ArcadeAction a) const { return held_[static_cast<unsigned>(a)]; }
    bool pressed(render::ArcadeAction a) const { return pressed_[static_cast<unsigned>(a)]; }

private:
    struct Rule {
        int scan = 0;
        render::Binding pad;
        unsigned slot = 0;
        unsigned action = 0;
        unsigned mask = 0;
    };
    std::vector<Rule> rules_;
    std::array<std::string, 3> selected_{};
    std::array<std::uint32_t, 3> instance_{};
    std::array<bool, render::kArcadeActionCount> held_{}, pressed_{}, wait_release_{};
    bool rearm_ = true;
};

}  // namespace dream::input
