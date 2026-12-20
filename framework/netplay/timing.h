#pragma once

#include <chrono>
#include <cmath>
#include <string>

#include <gekkonet.h>

namespace dream::netplay {

// Local display state only. Sample on the session thread, including during load barriers.
class TimingDisplay {
    using Clock = std::chrono::steady_clock;

public:
    bool due(Clock::time_point now) const { return now >= next_; }

    std::string sample(Clock::time_point now, const GekkoNetworkStats& net,
                       const GekkoRollbackStats& rb, unsigned idle_ms, unsigned delay,
                       unsigned runahead) {
        next_ = now + std::chrono::milliseconds(500);
        // Gekko retains last_frames indefinitely. A second correction at the
        // same depth must also restart the display timeout.
        if (rb.total_count != count_) {
            count_ = rb.total_count;
            expires_ = now + std::chrono::seconds(2);
        }
        const auto depth = count_ && now < expires_ ? rb.last_frames : 0u;
        const auto network = idle_ms >= 1500 ? std::string("?RTT-?J")
                                             : std::to_string(std::lround(net.avg_ping)) + "RTT-" +
                                                   std::to_string(std::lround(net.jitter)) + "J";
        return network + " " + std::to_string(delay) + "D " + std::to_string(runahead) + "RA " +
               std::to_string(depth) + "RB";
    }

private:
    Clock::time_point next_{}, expires_{};
    unsigned count_ = 0;
};

}  // namespace dream::netplay
