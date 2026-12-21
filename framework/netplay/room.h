#pragma once
#include <span>

#include "netplay/driver.h"
#include "netplay/network_sim.h"

namespace dream::netplay {
struct RoomOptions {
    explicit RoomOptions(RuleList entries = {});
    bool accepts(const RuleValues& values) const;

    RuleList definitions;
    RuleValues rules{};
    std::string peer;
    unsigned seat = 0, port = 10086;
    NetworkConditions network;
    bool ready = false, window = false, audio = false, realtime = false;
    unsigned wait_ms = 0, volume = 100;
    bool fixed_clock = false;
};

// Direct UDP between trusted peers. The lobby and Gekko share the same socket.
class Room {
public:
    explicit Room(const RoomOptions&);
    ~Room();
    void negotiate(Boot&, Parameters&, unsigned steps);
    void poll();
    void finish_poll();
    // False means retry later. Poll and control exchanges queue incoming inputs.
    bool send_input(std::span<const char> data);
    unsigned take_input(std::span<char> dest);
    std::uint64_t session() const;
    static constexpr int check_interval = 60;
    static bool check_due(int frame) {
        return frame >= 0 && frame % check_interval == check_interval - 1;
    }
    void check_confirmed(int frame, std::uint64_t state, std::uint64_t inputs, const Output&);
    unsigned checks_passed() const;
    int align_load(int marker, Load kind, int simulated, const std::function<void()>& pump);
    void barrier(unsigned kind, int frame, std::uint64_t state, std::uint64_t inputs,
                 const Output& output, const std::function<void()>& pump);

private:
    friend class Lobby;
    Room(const RoomOptions&, bool lobby);
    struct Link;
    std::unique_ptr<Link> link_;
};
int run_window(const SessionProfile&, bool window, unsigned volume,
               const std::function<int(OutputSink&)>&);
}  // namespace dream::netplay
