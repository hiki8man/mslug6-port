// Keep the public command entry stable. Window callbacks are supplied only
// by the launcher. Neither Gekko nor the command driver imports the lobby.
#include <stdexcept>
#include <utility>

#include "dream/log.h"

#include "netplay/command.h"
#include "netplay/headless.h"
#ifdef DREAM_WITH_RENDERER
#include "netplay/lobby_window.h"
#endif

namespace dream::netplay {

#ifdef DREAM_WITH_RENDERER
boot::LobbyExit open_lobby(boot::Live& live, const std::string& config, boot::StartMatch& match,
                           const std::function<UploadProbe(System&)>& probe, Adapter adapter) {
    Boot start;
    start.config = config;
    start.first = adapter.first_step;
    if (start.first < Adapter::earliest_step)
        throw std::invalid_argument("first VBlank must be positive");
    validate_rules(adapter);
    start.adapter = adapter;
    RoomOptions options(adapter.rules);
    options.window = options.realtime = true;
    return visit_lobby(live, match, start, options, kLobbyDefaults,
                       match_runner(start, probe, window_steps, false));
}
#endif

int headless(int argc, char** argv, const boot::GameProfile& game,
             const std::function<UploadProbe(System&)>& make_probe, Adapter adapter) {
    log::Session logging;
#ifdef DREAM_WITH_RENDERER
    constexpr DriverUI ui{run_lobby, run_window};
    return run_driver(argc, argv, game, make_probe, std::move(adapter), &ui);
#else
    return run_driver(argc, argv, game, make_probe, std::move(adapter));
#endif
}

}  // namespace dream::netplay
