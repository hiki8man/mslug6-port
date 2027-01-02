#pragma once

#include <array>
#include <memory>

#include "patches/patch.h"

namespace dream::mslug6::cheats {

std::unique_ptr<boot::Patch> make_time();
std::unique_ptr<boot::Patch> make_invincible(unsigned player);
std::unique_ptr<boot::Patch> make_rush(unsigned player);
std::unique_ptr<boot::Patch> make_ammo(unsigned player);
std::unique_ptr<boot::Patch> make_grenades(unsigned player);

template <auto Create, unsigned Player>
std::unique_ptr<boot::Patch> for_player() {
    static_assert(Player < 2);
    return Create(Player);
}

}  // namespace dream::mslug6::cheats

namespace dream::mslug6::patches {

std::unique_ptr<boot::Patch> make_maximum_brightness_patch();
std::unique_ptr<boot::Patch> make_stage_2_boss_sky_patch();
std::unique_ptr<boot::Patch> make_remove_overscan_bars_patch();
std::unique_ptr<boot::Patch> make_debug_menu_patch();
std::unique_ptr<boot::Patch> make_render_timing_patch();
std::unique_ptr<boot::Patch> make_loading_optimization_patch();
std::unique_ptr<boot::Patch> make_map_preload_patch();
std::unique_ptr<boot::Patch> make_experimental_60fps_patch();

// Factory order is also the menu order. Each boot gets fresh patch instances.
inline constexpr std::array kFactories{
    make_maximum_brightness_patch,
    make_stage_2_boss_sky_patch,
    make_remove_overscan_bars_patch,
    make_debug_menu_patch,
    make_render_timing_patch,
    make_loading_optimization_patch,
    make_map_preload_patch,
    make_experimental_60fps_patch,
    cheats::make_time,
    cheats::for_player<cheats::make_invincible, 0>,
    cheats::for_player<cheats::make_invincible, 1>,
    cheats::for_player<cheats::make_rush, 0>,
    cheats::for_player<cheats::make_rush, 1>,
    cheats::for_player<cheats::make_ammo, 0>,
    cheats::for_player<cheats::make_ammo, 1>,
    cheats::for_player<cheats::make_grenades, 0>,
    cheats::for_player<cheats::make_grenades, 1>,
};

}  // namespace dream::mslug6::patches
