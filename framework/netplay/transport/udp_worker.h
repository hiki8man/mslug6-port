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
    struct Packet {
        std::array<char, 4116> data;  // protocol 2 header and max Gekko payload
        int size;
    };
    Packet* next() noexcept {
        const auto pos = tail_.load(std::memory_order_relaxed);
        return pos - head_.load(std::memory_order_acquire) < N ? &slots_[pos % N] : nullptr;
    }
    void publish() noexcept {
        const auto pos = tail_.load(std::memory_order_relaxed);
        const unsigned size = pos + 1 - head_.load(std::memory_order_acquire);
        if (size > peak_)
            peak_ = size;
        tail_.store(pos + 1, std::memory_order_release);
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

// Owns I/O only, between the completed Hello exchange and the final Leave.
// Never interprets inputs, sends acknowledgments, or advances Gekko clocks.
class UdpWorker {
public:
    explicit UdpWorker(SOCKET fd);
    ~UdpWorker();
    bool submit(const char* data, int size) noexcept;
    int receive(char* data, int capacity);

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
    unsigned full_ = 0, dropped_ = 0;
    std::thread thread_;
};
}  // namespace dream::netplay
