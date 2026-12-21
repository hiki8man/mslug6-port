// Fallback for older adapters without NETPLAY_ENTRY or game/netplay/main.cpp.
// New adapters share the callbacks in game/main.cpp with the desktop menu.
#include "game/game.h"
#include "netplay/headless.h"

int main(int argc, char** argv) {
    return dream::netplay::headless(argc, argv, game::profile());
}
