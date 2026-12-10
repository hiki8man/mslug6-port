#include "game/cart.h"
#include "game/native/native.h"
#include "game/rom_setup.h"
#include "runtime/boot/boot.h"

int main(int argc, char** argv) {
    return dream::boot::run_game(
        argc, argv,
        {"mslug6", "Metal Slug 6", dream::mslug6::kCartLayout, dream::mslug6::prepare_mslug6_rom,
         dream::mslug6::native::set_enabled});
}
