#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

#include <winsock2.h>

namespace dream::netplay {

// One producer and one consumer per ring. The producer must finish copying a
// whole datagram before publishing it. A full ring never replaces old packets.
template <unsigned N>
class DatagramRing {
public:
    static constexpr unsigned capacity = N;
    struct Packet {
        std::array<char, 4116> data;  // protocol 2 header and max Gekko payload
        int size;
    };
    Packet* next() noexcept {
        const auto pos = tail_.load(std::memory_order_relaxed);
        return pos - head_.load(std::memory_order_acquire) < N ? &slots_[pos % N] : nullptr;
    }
    unsigned publish() noexcept {
        const auto pos = tail_.load(std::memory_order_relaxed);
        const unsigned size = pos + 1 - head_.load(std::memory_order_acquire);
        if (size > peak_)
            peak_ = size;
        tail_.store(pos + 1, std::memory_order_release);
        return size;
    }
    const Packet* front() const noexcept {
        const auto pos = head_.load(std::memory_order_relaxed);
        return pos == tail_.load(std::memory_order_acquire) ? nullptr : &slots_[pos % N];
    }
    void pop() noexcept { head_.fetch_add(1, std::memory_order_release); }
    unsigned peak() const noexcept { return peak_; }  // after join

private:
    static_assert(N && !(N & (N - 1)));
    std::array<Packet, N> slots_;
    std::atomic<unsigned> head_{0}, tail_{0};
    unsigned peak_ = 0;
};

// Tag queue pressure when it occurs, even if the consumer is busy pre-running.
// The session writes the phase and input drops. Only the I/O thread records
// raw datagrams. Read the counters after joining the worker.
struct ReceiveStats {
    enum Phase : unsigned { Boot, Sync, Play, Load, Finish, Count };
    struct Counts {
        unsigned packets = 0, peak = 0, dropped = 0, input_dropped = 0;
        void record(unsigned depth, bool overflow) noexcept {
            ++packets;
            if (overflow)
                ++dropped;
            if (depth > peak)
                peak = depth;
        }
    };
    std::array<Counts, Count> by_phase{};
    std::atomic<Phase> phase{Boot};

    Counts& current() noexcept { return by_phase[phase.load(std::memory_order_relaxed)]; }
};

// Owns I/O only, between the completed Hello exchange and the final Leave.
// Never interprets inputs, sends acknowledgments, or advances Gekko clocks.
class UdpWorker {
public:
    explicit UdpWorker(SOCKET fd);
    ~UdpWorker();
    bool submit(const char* data, int size) noexcept;
    int receive(char* data, int capacity);
    void set_phase(ReceiveStats::Phase phase) noexcept {
        stats_.phase.store(phase, std::memory_order_relaxed);
    }
    void drop_input() noexcept { ++stats_.current().input_dropped; }

private:
    using Clock = std::chrono::steady_clock;
    struct Traffic {
        Clock::time_point last{};
        unsigned packets = 0, errors = 0;
        long long gap = 0;
        void record();
    };
    void run() noexcept;
    bool flush() noexcept;
    bool drain() noexcept;
    bool fail(int code) noexcept;
    void release() noexcept;
    SOCKET fd_;
    WSAEVENT io_ = WSA_INVALID_EVENT, wake_ = WSA_INVALID_EVENT;
    std::atomic<bool> stopping_{false};
    std::atomic<int> error_{0};
    DatagramRing<256> tx_, rx_;
    Traffic sent_, received_;
    unsigned full_ = 0;
    ReceiveStats stats_;
    std::thread thread_;
};
}  // namespace dream::netplay
