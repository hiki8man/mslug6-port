#pragma once

#include <optional>

#include "netplay/room.h"

namespace dream::netplay {

struct LobbyState {
    unsigned port = 0;  // Host port, including any automatic fallback.
    bool connected = false, local_ready = false, peer_ready = false;
    unsigned difficulty = 4;
    bool blood = true;
    unsigned delay = 2, ra = 1;
    std::optional<unsigned> rtt_ms;
};

// Driven by the window thread. Each poll drains a bounded number of packets.
// Once poll returns a room, its existing socket belongs to the match.
class Lobby {
public:
    Lobby(const RoomOptions&, const Parameters&, const std::string& config);
    ~Lobby();
    const LobbyState& state() const;
    void set_rules(unsigned difficulty, bool blood, unsigned delay, unsigned ra);
    void ready(bool value);
    // Wait at most timeout_ms for a datagram before polling the room.
    std::unique_ptr<Room> poll(unsigned timeout_ms = 0);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace dream::netplay
