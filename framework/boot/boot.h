#pragma once

#include "session/game_profile.h"

namespace dream::boot {

#ifdef DREAM_WITH_RENDERER
int run_game(int argc, char** argv, const GameProfile& game, OpenLobby lobby);
#endif
int run_game(int argc, char** argv, const GameProfile& game);

}  // namespace dream::boot
