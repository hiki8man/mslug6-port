#include "netplay/transport/udp_worker.h"

#include <cstring>
#include <stdexcept>

#include "dream/log.h"

namespace dream::netplay {

UdpWorker::UdpWorker(SOCKET fd) : fd_(fd) {
    io_ = WSACreateEvent();
    wake_ = WSACreateEvent();
    try {
        if (!io_ || !wake_ || WSAEventSelect(fd_, io_, FD_READ | FD_WRITE) == SOCKET_ERROR)
            throw std::runtime_error("UDP event setup failed");
        thread_ = std::thread(&UdpWorker::run, this);
    } catch (...) {
        release();
        throw;
    }
}

void UdpWorker::release() noexcept {
    WSAEventSelect(fd_, nullptr, 0);
    if (io_)
        WSACloseEvent(io_);
    if (wake_)
        WSACloseEvent(wake_);
}

UdpWorker::~UdpWorker() {
    stopping_.store(true);
    WSASetEvent(wake_);
    thread_.join();
    release();
    DREAM_LOG_INFO(Netplay,
                   "UDP tx=%u rx=%u tx_peak=%u rx_peak=%u tx_busy=%u rx_dropped=%u "
                   "tx_gap_ms=%lld rx_gap_ms=%lld send_errors=%u recv_errors=%u error=%d",
                   sent_.packets, received_.packets, tx_.peak(), rx_.peak(), full_, dropped_,
                   sent_.gap, received_.gap, sent_.errors, received_.errors, error_.load());
}

void UdpWorker::Traffic::record() {
    const auto now = Clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - last).count();
    if (packets && elapsed > gap)
        gap = elapsed;
    ++packets;
    last = now;
}

bool UdpWorker::submit(const char* data, int size) noexcept {
    auto* slot = tx_.next();
    if (!slot || size <= 0 || size > static_cast<int>(slot->data.size())) {
        ++full_;
        return false;
    }
    std::memcpy(slot->data.data(), data, size);
    slot->size = size;
    tx_.publish();
    WSASetEvent(wake_);
    return true;
}

int UdpWorker::receive(char* data, int capacity) {
    if (error_.load())
        throw std::runtime_error("UDP worker failed");
    const auto* slot = rx_.front();
    if (!slot)
        return 0;
    const auto n = slot->size;
    if (n > capacity)
        throw std::runtime_error("UDP receive buffer too small");
    std::memcpy(data, slot->data.data(), n);
    rx_.pop();
    return n;
}

bool UdpWorker::fail(int code) noexcept {
    error_.store(code);
    return false;
}

bool UdpWorker::flush() noexcept {
    // Limit each pass so a burst cannot starve receive processing or shutdown.
    for (unsigned i = 0; i < 64; ++i) {
        const auto* packet = tx_.front();
        if (!packet)
            return true;
        if (send(fd_, packet->data.data(), packet->size, 0) == SOCKET_ERROR) {
            const auto code = WSAGetLastError();
            if (code == WSAEWOULDBLOCK)
                return true;  // FD_WRITE wakes us again
            ++sent_.errors;
            if (code != WSAECONNRESET)
                return fail(code);
        } else {
            sent_.record();
        }
        tx_.pop();
    }
    if (tx_.front())
        WSASetEvent(wake_);
    return true;
}

bool UdpWorker::drain() noexcept {
    DatagramRing<256>::Packet scratch;
    for (unsigned i = 0; i < 64; ++i) {
        auto* slot = rx_.next();
        auto& packet = slot ? *slot : scratch;
        const auto n = recv(fd_, packet.data.data(), static_cast<int>(packet.data.size()), 0);
        if (n == SOCKET_ERROR) {
            const auto code = WSAGetLastError();
            if (code == WSAEWOULDBLOCK)
                return true;
            ++received_.errors;
            if (code == WSAECONNRESET || code == WSAEMSGSIZE)
                continue;
            return fail(code);
        }
        if (!n)
            continue;
        received_.record();
        if (slot) {
            packet.size = n;
            rx_.publish();
        } else {
            ++dropped_;
        }
    }
    return true;
}

void UdpWorker::run() noexcept {
    WSAEVENT events[]{io_, wake_};
    while (!stopping_.load()) {
        const auto event = WSAWaitForMultipleEvents(2, events, FALSE, WSA_INFINITE, FALSE);
        if (event == WSA_WAIT_FAILED) {
            fail(WSAGetLastError());
            return;
        }
        // Reset before consuming. A producer arriving afterwards leaves wake_
        // signalled for the next pass, including during a simultaneous FD_READ.
        WSAResetEvent(wake_);
        WSANETWORKEVENTS network{};
        if (WSAEnumNetworkEvents(fd_, io_, &network) == SOCKET_ERROR) {
            fail(WSAGetLastError());
            return;
        }
        if (!flush() || !drain())
            return;
    }
    flush();  // best effort for the final ACK, never wait for a stalled peer
}
}  // namespace dream::netplay
