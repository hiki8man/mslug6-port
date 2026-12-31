#include "doctest.h"
#include "netplay/command.h"
#include "netplay/headless.h"
#include "session/game_profile.h"

namespace dream::netplay {

TEST_CASE("command line links the full network entry and can run without a lobby") {
    boot::GameProfile game{};
    char app[] = "test";
    char help[] = "--help";
    char* args[] = {app, help};
    CHECK(headless(2, args, game) == 0);
    CHECK(run_driver(2, args, game, {}, {}) == 0);
}

}  // namespace dream::netplay
