#include <array>

#include "game/cart.h"
#include "game/native/native.h"
#include "game/rom_setup.h"
#include "game/sprite_draws.h"
#include "runtime/boot/boot.h"

namespace dream::boot {

std::unique_ptr<ArcadeSettings> make_mslug6_arcade_settings();
std::unique_ptr<Patch> make_maximum_brightness_patch();
std::unique_ptr<Patch> make_remove_overscan_bars_patch();
std::unique_ptr<Patch> make_stage_2_boss_sky_patch();
std::unique_ptr<Patch> make_debug_menu_patch();
std::unique_ptr<Patch> make_loading_optimization_patch();
std::unique_ptr<Patch> make_section_112_patch();

}  // namespace dream::boot

int main(int argc, char** argv) {
    using namespace dream::boot;
    constexpr std::array patches{
        make_maximum_brightness_patch,   make_stage_2_boss_sky_patch,
        make_remove_overscan_bars_patch, make_debug_menu_patch,
        make_loading_optimization_patch, make_section_112_patch,
    };
    const GameProfile game{
        .id = "mslug6",
        .title = "Metal Slug 6",
        .cart = dream::mslug6::kCartLayout,
        .patches = patches,
        .prepare_rom = dream::mslug6::prepare_mslug6_rom,
        .set_native = dream::mslug6::native::set_enabled,
        .arcade_settings = make_mslug6_arcade_settings,
#ifdef DREAM_WITH_RENDERER
        .enable_sprite_tags = dream::mslug6::enable_sprite_tags,
        .capture_sprite_tags = dream::mslug6::capture_sprite_tags,
#endif
    };
    return run_game(argc, argv, game);
}
