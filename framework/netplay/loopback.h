#pragma once

#include <cstdint>
#include <memory>

#include <gekkonet.h>

namespace dream::netplay {

// Diagnostic transport. The socket is connected exclusively to the other
// local test process. No room protocol or external interfaces are exposed.
class Loopback {
public:
    Loopback(unsigned base_port, int seat, unsigned lag_ms);
    ~Loopback();
    GekkoNetAdapter adapter;
    GekkoNetAddress address;

private:
    struct Link;
    std::unique_ptr<Link> link_;
    static thread_local Link* active_;
};

}  // namespace dream::netplay
