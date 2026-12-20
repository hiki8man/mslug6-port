#pragma once
#include "netplay/driver.h"

namespace dream::netplay {
struct RoomOptions {
    std::string peer, nvram;
    unsigned seat = 0, port = 39061, lag = 0, difficulty = 4;
    bool ready = false, window = false, audio = false, realtime = false;
    unsigned wait_ms = 0, volume = 100;
    bool fixed_clock = false;
};

// Trusted LAN only. Control traffic stays separate from Gekko input datagrams.
class Room {
public:
    explicit Room(const RoomOptions&);
    ~Room();
    void negotiate(Boot&, Parameters&, unsigned steps);
    void poll();
    void finish_poll();
    std::uint64_t session() const;
    int align_load(int marker, Load kind, int simulated, const std::function<void()>& pump);
    void barrier(unsigned kind, int frame, std::uint64_t state, std::uint64_t inputs,
                 const Output& output, const std::function<void()>& pump);

private:
    struct Link;
    std::unique_ptr<Link> link_;
};
int run_window(const SessionProfile&, bool window, unsigned volume,
               const std::function<int(OutputSink&)>&);
}  // namespace dream::netplay
