#pragma once

#include <memory>

#include <gekkonet.h>

namespace dream::netplay {

class Room;

// Use the connected room socket, or a dedicated loopback pair for diagnostics.
class UdpPair {
public:
    UdpPair(unsigned base_port, int seat, unsigned lag_ms, Room* room = nullptr);
    ~UdpPair();
    GekkoNetAdapter adapter;
    GekkoNetAddress address;

private:
    struct Link;
    std::unique_ptr<Link> link_;
    static thread_local Link* active_;
};

}  // namespace dream::netplay
