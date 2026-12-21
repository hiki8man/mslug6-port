#pragma once

#include <memory>

#include "netplay/network_sim.h"
#include <gekkonet.h>

namespace dream::netplay {

class Room;

// Use the connected room socket, or a dedicated loopback pair for diagnostics.
class UdpPair {
public:
    UdpPair(unsigned base_port, int seat, NetworkConditions, Room* room = nullptr);
    ~UdpPair();
    PacketCounts counts() const;
    GekkoNetAdapter adapter;
    GekkoNetAddress address;

private:
    struct Link;
    std::unique_ptr<Link> link_;
    static thread_local Link* active_;
};

}  // namespace dream::netplay
