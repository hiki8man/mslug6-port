#include "game.h"

#if defined(DREAM_NETPLAY) && defined(DREAM_WITH_RENDERER)
#include "game/netplay/profile.h"
#include "netplay/headless.h"
#endif

int main(int argc, char** argv) {
    auto profile = game::profile();
#if defined(DREAM_NETPLAY) && defined(DREAM_WITH_RENDERER)
    profile.open_lobby = [](dream::boot::Live& live, const std::string& config,
                            dream::boot::StartMatch& match) {
        return dream::netplay::open_lobby(live, config, match, game::uploads,
                                          game::netplay_adapter());
    };
    if (argc > 1 && (std::string_view(argv[1]) == "--lobby" ||
                     std::string_view(argv[1]) == "--replay-netplay"))
        return dream::netplay::headless(argc, argv, profile, game::uploads,
                                        game::netplay_adapter());
#endif
    return dream::boot::run_game(argc, argv, profile);
}
