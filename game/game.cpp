#include "game.h"

#include <array>

#include "aw_project.h"
#include "game/native/native.h"
#include "game/render/sprite_draws.h"

namespace dream::boot {

std::unique_ptr<ArcadeSettings> make_mslug6_arcade_settings();
std::unique_ptr<Patch> make_maximum_brightness_patch();
std::unique_ptr<Patch> make_remove_overscan_bars_patch();
std::unique_ptr<Patch> make_stage_2_boss_sky_patch();
std::unique_ptr<Patch> make_debug_menu_patch();
std::unique_ptr<Patch> make_loading_optimization_patch();
std::unique_ptr<Patch> make_section_112_patch();

}  // namespace dream::boot

dream::boot::GameProfile game::profile() {
    static constexpr std::array patches{
        dream::boot::make_maximum_brightness_patch,   dream::boot::make_stage_2_boss_sky_patch,
        dream::boot::make_remove_overscan_bars_patch, dream::boot::make_debug_menu_patch,
        dream::boot::make_loading_optimization_patch, dream::boot::make_section_112_patch,
    };
    auto result = dream::project::kProfile;
    result.patches = patches;
    result.set_native = dream::mslug6::native::set_enabled;
    result.arcade_settings = dream::boot::make_mslug6_arcade_settings;
#ifdef DREAM_WITH_RENDERER
    result.enable_sprite_tags = dream::mslug6::enable_sprite_tags;
    result.capture_sprite_tags = dream::mslug6::capture_sprite_tags;
#endif
    return result;
}
