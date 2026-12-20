#include "netplay/loopback.h"

#include <array>
#include <chrono>
#include <deque>
#include <stdexcept>
#include <vector>

#include <winsock2.h>

namespace dream::netplay {
namespace {
using Clock = std::chrono::steady_clock;
struct Datagram {
    Clock::time_point due;
    std::vector<char> bytes;
};
struct Winsock {
    Winsock() {
        WSADATA info{};
        if (WSAStartup(MAKEWORD(2, 2), &info))
            throw std::runtime_error("WSAStartup failed");
    }
    ~Winsock() { WSACleanup(); }
};
}  // namespace

struct Loopback::Link {
    Winsock api;
    SOCKET fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in peer{};
    std::chrono::milliseconds lag{};
    std::deque<Datagram> queue;
    std::array<GekkoNetResult*, 64> results{};
    std::array<GekkoNetResult, 64> batch{};
    std::array<std::array<char, 4096>, 64> buffers{};

    ~Link() {
        if (fd != INVALID_SOCKET)
            closesocket(fd);
    }

    void flush() {
        while (!queue.empty() && queue.front().due <= Clock::now()) {
            const auto& packet = queue.front().bytes;
            const int n = send(fd, packet.data(), static_cast<int>(packet.size()), 0);
            if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK)
                return;
            if (n < 0 && WSAGetLastError() != WSAECONNRESET)
                throw std::runtime_error("loopback send failed");
            queue.pop_front();
        }
    }

    GekkoNetResult** receive(int* count) {
        flush();
        *count = 0;
        for (unsigned i = 0; i < batch.size(); ++i) {
            const int n = recv(fd, buffers[i].data(), static_cast<int>(buffers[i].size()), 0);
            if (n < 0) {
                const auto error = WSAGetLastError();
                if (error == WSAEWOULDBLOCK || error == WSAECONNRESET)
                    break;
                throw std::runtime_error("loopback receive failed");
            }
            batch[i] = {{&peer, sizeof(peer)}, static_cast<unsigned>(n), buffers[i].data()};
            results[i] = &batch[i];
            ++*count;
        }
        return results.data();
    }
};
thread_local Loopback::Link* Loopback::active_ = nullptr;

Loopback::Loopback(unsigned base, int seat, unsigned lag_ms) : link_(std::make_unique<Link>()) {
    if (active_ || base < 1024 || base > 65534 || seat < 0 || seat > 1 || lag_ms > 250)
        throw std::invalid_argument("invalid loopback settings");
    auto& link = *link_;
    link.lag = std::chrono::milliseconds(lag_ms);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    local.sin_port = htons(static_cast<unsigned short>(base + seat));
    link.peer = local;
    link.peer.sin_port = htons(static_cast<unsigned short>(base + 1 - seat));
    u_long enabled = 1;
    if (bind(link.fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) ||
        connect(link.fd, reinterpret_cast<sockaddr*>(&link.peer), sizeof(link.peer)) ||
        ioctlsocket(link.fd, FIONBIO, &enabled))
        throw std::runtime_error("cannot open loopback UDP pair");
    active_ = &link;
    address = {&link.peer, sizeof(link.peer)};
    adapter.send_data = [](GekkoNetAddress*, const char* data, int n) {
        if (n <= 0 || n > 4096 || active_->queue.size() >= 4096)
            throw std::runtime_error("loopback packet limit exceeded");
        active_->queue.push_back({Clock::now() + active_->lag, {data, data + n}});
        active_->flush();
    };
    adapter.receive_data = [](int* count) { return active_->receive(count); };
    adapter.free_data = [](void*) {};  // batch storage is owned until the next poll
}
Loopback::~Loopback() {
    active_ = nullptr;
}

}  // namespace dream::netplay
