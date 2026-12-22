#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>

#include <gekkonet.h>

namespace dream::netplay {

// Host time only. A verified load is the only reason to suspend SDK expiry.
// Control exchanges and the independent confirmation deadline remain bounded.
class PeerHealth {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    static constexpr unsigned timeout_ms = 15000;
    void boundary(bool loading, Time now) {
        loading_ = loading;
        resume_ = now + std::chrono::seconds(5);
    }
    unsigned timeout(Time now) const { return loading_ || now < resume_ ? 0u : timeout_ms; }
    bool waiting(Time now, unsigned idle_ms) const { return timeout(now) && idle_ms >= 3000; }

private:
    Time resume_{};
    bool loading_ = false;
};

// An exhausted window on a successful advance is not a stall. Open only
// on a failed real attempt and close on receipt, before resimulation.
struct InputQuality {
    using Time = PeerHealth::Time;
    unsigned unacked = 0, waits = 0;
    std::uint64_t total_ms = 0, longest_ms = 0, sample_gap_ms = 0;
    bool waiting = false, sampled = false;
    Time since{}, last{};
    void sample(Time now) {
        if (sampled)
            sample_gap_ms = std::max(sample_gap_ms, ms(now - last));
        last = now;
        sampled = true;
    }
    void observe(Time now, const GekkoPeerInputStats& peer, bool failed_attempt) {
        unacked = std::max(unacked, peer.unacked_frames);
        if (!peer.prediction_exhausted) {
            close(now);
        } else if (!waiting && failed_attempt) {
            waiting = true;
            since = now;
            ++waits;
        }
    }
    void close(Time now) {
        if (!waiting)
            return;
        const auto elapsed = ms(now - since);
        total_ms += elapsed;
        longest_ms = std::max(longest_ms, elapsed);
        waiting = false;
    }
    static std::uint64_t ms(PeerHealth::Clock::duration span) {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(span).count());
    }
};

}  // namespace dream::netplay
