#include "game.h"

#ifdef DREAM_NETPLAY
#include "netplay/launch.h"
#endif

int main(int argc, char** argv) {
    const auto profile = game::profile();
#ifdef DREAM_NETPLAY
    dream::netplay::Adapter adapter;
    // Provide verified title-specific callbacks, rules and patch keys here.
    // Set first_step to a later VBlank if boot cannot yield between latches.
#ifdef AW_NETPLAY_DRIVER
    return dream::netplay::headless(argc, argv, profile, {}, adapter);
#else
    return dream::netplay::launch(argc, argv, profile, adapter);
#endif
#else
    return dream::boot::run_game(argc, argv, profile);
#endif
}
