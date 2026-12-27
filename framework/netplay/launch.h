#pragma once

#include <string_view>
#include <utility>

#include "boot/boot.h"
#include "netplay/headless.h"

namespace dream::netplay {

// Share one title definition between command-line sessions and every lobby
// visit. Neither the adapter nor its callback is process-global.
inline int launch(int argc, char** argv, const boot::GameProfile& game, Adapter adapter = {},
                  std::function<UploadProbe(System&)> probe = {}) {
#ifdef DREAM_WITH_RENDERER
    if (argc > 1 && (std::string_view(argv[1]) == "--lobby" ||
                     std::string_view(argv[1]) == "--replay-netplay"))
        return headless(argc, argv, game, probe, adapter);
    return boot::run_game(argc, argv, game,
        [bound = bind_adapter(game, adapter), make_probe = std::move(probe)](
            boot::Live& live, const std::string& config, boot::StartMatch& match) {
            return open_lobby(live, config, match, make_probe, bound);
        });
#else
    (void)adapter;
    (void)probe;
    return boot::run_game(argc, argv, game);
#endif
}

}  // namespace dream::netplay
