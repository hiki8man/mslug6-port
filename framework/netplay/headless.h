#pragma once
#include "netplay/machine.h"

#ifdef DREAM_WITH_RENDERER
#include "boot/lobby.h"
#endif

namespace dream::netplay {
#ifdef DREAM_WITH_RENDERER
boot::LobbyExit open_lobby(boot::Live& live, const std::string& config, boot::StartMatch& match,
                           const std::function<UploadProbe(System&)>& probe, Adapter adapter);
#endif
int headless(int argc, char** argv, const boot::GameProfile&,
             const std::function<UploadProbe(System&)>& probe, Adapter adapter);
}  // namespace dream::netplay
