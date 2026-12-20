#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "dream/render/arcade_input.h"

namespace dream::input {

class DeviceManager;

// Compiled on rebind. Only the selected profile for each seat is sampled.
class InputMapper {
public:
    void configure(const render::ArcadeInputMap& map);
    bool menu_key(int scan, bool menu_open) const;
    // A digital press and release may arrive in the same pump. Only player
    // actions get these extra edges. Held and system controls use their old paths.
    using Presses = std::array<bool, render::kArcadeActionCount>;
    void key_down(Presses& out, int scan) const;
    void button_down(Presses& out, std::uint32_t instance, std::string_view button) const;
    void update(const DeviceManager& devices, const bool* keys, bool blocked, bool menu_open,
                bool menu_press = false, const Presses& taps = {});
    bool player_active(unsigned slot) const { return slot < 2 && active_[slot]; }
    bool held(render::ArcadeAction a) const { return held_[static_cast<unsigned>(a)]; }
    bool pressed(render::ArcadeAction a) const { return pressed_[static_cast<unsigned>(a)]; }

private:
    struct Rule {
        int scan = 0;
        render::Binding pad;
        unsigned slot = 0;
        unsigned action = 0;
        unsigned mask = 0;
        void apply(Presses& out) const;
    };
    std::vector<Rule> rules_;
    std::array<std::string, 3> selected_{};
    std::array<std::uint32_t, 3> instance_{};
    Presses held_{}, pressed_{}, wait_release_{};
    std::array<bool, 2> active_{};
    bool rearm_ = true;
};

}  // namespace dream::input
