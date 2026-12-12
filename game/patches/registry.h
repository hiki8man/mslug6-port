#pragma once

#include <array>
#include <memory>

#include "patches/patches.h"

namespace dream::mslug6::patches {

std::unique_ptr<boot::Patch> make_maximum_brightness_patch();
std::unique_ptr<boot::Patch> make_stage_2_boss_sky_patch();
std::unique_ptr<boot::Patch> make_remove_overscan_bars_patch();
std::unique_ptr<boot::Patch> make_debug_menu_patch();
std::unique_ptr<boot::Patch> make_loading_optimization_patch();
std::unique_ptr<boot::Patch> make_section_112_patch();

// Factory order is also the menu order. Each boot gets fresh patch instances.
inline constexpr std::array kFactories{
    make_maximum_brightness_patch, make_stage_2_boss_sky_patch,     make_remove_overscan_bars_patch,
    make_debug_menu_patch,         make_loading_optimization_patch, make_section_112_patch,
};

}  // namespace dream::mslug6::patches
