#pragma once

#include <cstdint>
#include <optional>
#include <random>
#include <stdexcept>

namespace dream::netplay {

// One-way, outbound Gekko datagrams. Room control exchanges bypass the simulator.
struct NetworkConditions {
    unsigned lag_ms = 0, jitter_ms = 0, loss_pct = 0;
    unsigned burst_every = 0, burst_count = 0, seed = 1;

    bool valid() const {
        return lag_ms <= 250 && jitter_ms <= 250 && loss_pct <= 100 &&
               ((!burst_every && !burst_count) || (burst_count && burst_count < burst_every));
    }
};

struct PacketCounts {
    std::uint64_t packets = 0, lost = 0, burst = 0;
};

class PacketSimulator {
public:
    PacketSimulator(NetworkConditions conditions, unsigned seat)
        : config_(conditions), random_(conditions.seed ^ (seat * 0x9e3779b9u)) {
        if (!conditions.valid() || seat > 1)
            throw std::invalid_argument("invalid network simulation settings");
    }

    // A fixed number of engine draws per packet keeps the loss pattern stable
    // when changing latency. Derive delays from packet order, never wall time.
    std::optional<unsigned> next_delay_ms() {
        ++counts_.packets;
        if (!config_.jitter_ms && !config_.loss_pct && !config_.burst_every)
            return config_.lag_ms;
        const unsigned roll = random_() % 100u;
        const unsigned delay = config_.lag_ms + random_() % (2 * config_.jitter_ms + 1);
        if (config_.burst_every && counts_.packets >= config_.burst_every &&
            counts_.packets % config_.burst_every < config_.burst_count) {
            ++counts_.burst;
            return std::nullopt;
        }
        if (roll < config_.loss_pct) {
            ++counts_.lost;
            return std::nullopt;
        }
        return delay > config_.jitter_ms ? delay - config_.jitter_ms : 0u;
    }

    PacketCounts counts() const { return counts_; }

private:
    NetworkConditions config_;
    std::mt19937 random_;
    PacketCounts counts_;
};

}  // namespace dream::netplay
