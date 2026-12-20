#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include <gekkonet.h>

namespace dream::netplay {

// A connected UDP pair, restricted to loopback unless a peer is explicitly supplied.
class UdpPair {
public:
    UdpPair(unsigned base_port, int seat, unsigned lag_ms, const std::string& peer = "127.0.0.1",
            std::uint64_t session = 0);
    ~UdpPair();
    GekkoNetAdapter adapter;
    GekkoNetAddress address;

private:
    struct Link;
    std::unique_ptr<Link> link_;
    static thread_local Link* active_;
};

}  // namespace dream::netplay
