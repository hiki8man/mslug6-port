#include "game/game.h"
#include "game/netplay/profile.h"
#include "netplay/headless.h"

int main(int argc, char** argv) {
    return dream::netplay::headless(argc, argv, game::profile(), game::uploads,
                                    game::netplay_adapter());
}
