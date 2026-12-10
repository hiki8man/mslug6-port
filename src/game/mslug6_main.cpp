#include <array>

#include "game/cart.h"
#include "game/native/native.h"
#include "game/rom_setup.h"
#include "runtime/boot/boot.h"

namespace dream::boot {

std::unique_ptr<ArcadeSettings> make_mslug6_arcade_settings();
std::unique_ptr<Patch> make_maximum_brightness_patch();
std::unique_ptr<Patch> make_stage_2_boss_sky_patch();
std::unique_ptr<Patch> make_debug_menu_patch();
std::unique_ptr<Patch> make_loading_optimization_patch();
std::unique_ptr<Patch> make_section_112_patch();

}  // namespace dream::boot

int main(int argc, char** argv) {
    using namespace dream::boot;
    constexpr std::array patches{
        make_maximum_brightness_patch,
        make_stage_2_boss_sky_patch,
        make_debug_menu_patch,
        make_loading_optimization_patch,
        make_section_112_patch,
    };
    return run_game(argc, argv,
                    {"mslug6", "Metal Slug 6", dream::mslug6::kCartLayout, patches,
                     dream::mslug6::prepare_mslug6_rom, dream::mslug6::native::set_enabled,
                     make_mslug6_arcade_settings});
}
