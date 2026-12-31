#pragma once

#include <functional>
#include <string>

#include "netplay/room.h"

namespace dream::netplay {

using PlayMatch =
    std::function<int(SessionProfile&, Room&, const RoomOptions&, Parameters, OutputSink*)>;

// The command driver can also be embedded without linking a lobby or renderer.
struct DriverUI {
    int (*run_lobby)(const char*, const boot::GameProfile&, const Boot&, const RoomOptions&,
                     Parameters, const PlayMatch&);
    int (*run_window)(const SessionProfile&, bool, unsigned,
                      const std::function<int(OutputSink&)>&);
};

inline constexpr unsigned window_steps = 1000000;
inline constexpr Parameters kLobbyDefaults{{2, 2}, 1};

PlayMatch match_runner(const Boot&, const std::function<UploadProbe(System&)>&, unsigned steps,
                       bool pulse, std::string record = {});
void validate_rules(const Adapter&);
int run_driver(int argc, char** argv, const boot::GameProfile&,
               const std::function<UploadProbe(System&)>&, Adapter, const DriverUI* ui = nullptr);

}  // namespace dream::netplay
