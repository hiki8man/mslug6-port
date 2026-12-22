#include "game.h"

#ifdef DREAM_NETPLAY
#include "netplay/headless.h"

namespace {
namespace net = dream::netplay;

net::Adapter session(const dream::boot::GameProfile& profile) {
    net::Adapter adapter;
    // Choose a later VBlank here if boot cannot yield between input latches.
    adapter.first_step = net::Adapter::earliest_step;
    // Register only verified title-specific callbacks and patch keys here.
    return net::bind_adapter(profile, adapter);
}

net::UploadProbe uploads(dream::System&) {
    return {};
}
}  // namespace
#endif

int main(int argc, char** argv) {
    auto profile = game::profile();
#ifdef AW_NETPLAY_DRIVER
    return net::headless(argc, argv, profile, uploads, session(profile));
#else
#if defined(DREAM_NETPLAY) && defined(DREAM_WITH_RENDERER)
    profile.open_lobby = [](dream::boot::Live& live, const std::string& config,
                            dream::boot::StartMatch& match) {
        return net::open_lobby(live, config, match, uploads, session(game::profile()));
    };
    if (argc > 1 && (std::string_view(argv[1]) == "--lobby" ||
                     std::string_view(argv[1]) == "--replay-netplay"))
        return net::headless(argc, argv, profile, uploads, session(profile));
#endif
    return dream::boot::run_game(argc, argv, profile);
#endif
}
