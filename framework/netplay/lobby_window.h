#pragma once

#include <memory>

#include "boot/lobby.h"
#include "netplay/room.h"

namespace dream::netplay {

using PlayMatch =
    std::function<int(SessionProfile&, Room&, const RoomOptions&, Parameters, OutputSink*)>;

int run_lobby(const char* executable, const boot::GameProfile& game, const Boot& start,
              const RoomOptions& defaults, Parameters requested, const PlayMatch& play);
// Borrow the paused offline frame. A confirmed room outlives that renderer.
boot::LobbyExit visit_lobby(boot::Live& live, boot::StartMatch& match, const Boot& start,
                            const RoomOptions& defaults, Parameters requested,
                            const PlayMatch& play);
std::unique_ptr<boot::Live> start_window(render::Window& host, const SessionProfile& session);
int play_window(boot::Live& live, const SessionProfile& session, unsigned volume,
                const std::function<int(OutputSink&)>& run, bool& closed);
}  // namespace dream::netplay
