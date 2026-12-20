#include "netplay/room.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <thread>

// clang-format off
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <timeapi.h>
// clang-format on

namespace dream::netplay {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Bytes = std::span<const std::uint8_t>;
constexpr unsigned chunk = 1024, chip = 128 * 1024;
constexpr std::uint32_t magic = 0x324e5741;
enum Code : std::uint32_t { Data = 1, Ack, Leave };
struct Header {
    std::uint32_t tag, seq, code, from, to;
};
struct Hello {
    std::uint64_t build, config, rtc, battery;
    std::uint32_t first, steps, level, delay, ra, rb, seat, paced;
};
struct Point {
    std::uint64_t state, inputs, ta, pcm;
    std::int32_t frame;
    std::uint32_t kind;
};
static_assert(sizeof(Header) == 20 && sizeof(Hello) == 64 && sizeof(Point) == 40);
void check(bool ok, const char* reason) {
    if (!ok)
        throw std::runtime_error(reason);
}
std::uint64_t sum(Bytes data, std::uint64_t h = 14695981039346656037ull) {
    for (auto v : data) h = (h ^ v) * 1099511628211ull;
    return h;
}
std::uint64_t file_id(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    std::array<std::uint8_t, 16384> buf;
    auto h = sum({});
    while (file) {
        file.read(reinterpret_cast<char*>(buf.data()), buf.size());
        h = sum(Bytes(buf).first(static_cast<size_t>(file.gcount())), h);
    }
    check(file.eof() && !file.bad(), "cannot identify build or configuration");
    return h;
}
std::uint64_t build_id() {
    std::wstring name(32768, 0);
    auto n = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    check(n && n < name.size(), "cannot identify executable");
    name.resize(n);
    return file_id(name);
}
void read_chip(const std::filesystem::path& path, std::uint8_t* out) {
    std::ifstream file(path, std::ios::binary);
    check(file.read(reinterpret_cast<char*>(out), chip) && file.peek() == EOF,
          "expected a 128 KiB board image");
}
}  // namespace

struct Room::Link {
    RoomOptions settings;
    SOCKET fd = INVALID_SOCKET;
    std::uint32_t local = std::random_device{}() | 1u, remote = 0, seq = 1;
    bool left = false, timer = false;
    explicit Link(const RoomOptions& opt) : settings(opt) {
        WSADATA data{};
        check(!WSAStartup(MAKEWORD(2, 2), &data), "WSAStartup failed");
        timer = timeBeginPeriod(1) == TIMERR_NOERROR;
    }
    ~Link() {
        if (fd != INVALID_SOCKET) {
            if (remote && !left)
                for (int i = 0; i < 3; ++i) send_packet(Leave, seq, {});
            closesocket(fd);
        }
        if (timer)
            timeEndPeriod(1);
        WSACleanup();
    }
    void open() {
        const auto& o = settings;
        check(o.ready && o.seat >= 1 && o.seat <= 2, "both players must opt in with --ready");
        check(o.port >= 1024 && o.port <= 65532 && o.lag <= 250 && o.difficulty >= 1 &&
                  o.difficulty <= 8 && o.wait_ms <= 10000 && o.volume <= 100,
              "invalid LAN settings");
        sockaddr_in peer{}, here{};
        here.sin_family = peer.sin_family = AF_INET;
        here.sin_port = htons(static_cast<unsigned short>(o.port + 1 + o.seat));
        peer.sin_port = htons(static_cast<unsigned short>(o.port + 4 - o.seat));
        check(InetPtonA(AF_INET, o.peer.c_str(), &peer.sin_addr) == 1,
              "expected peer IPv4 address");
        const auto ip = ntohl(peer.sin_addr.s_addr);
        check(ip && ip < 0xe0000000u, "expected unicast IPv4 address");
        if (ip == INADDR_LOOPBACK)
            here.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        u_long on = 1;
        check(fd != INVALID_SOCKET && !bind(fd, reinterpret_cast<sockaddr*>(&here), sizeof(here)) &&
                  !connect(fd, reinterpret_cast<sockaddr*>(&peer), sizeof(peer)) &&
                  !ioctlsocket(fd, FIONBIO, &on),
              "cannot open LAN control port");
    }
    void send_packet(Code code, std::uint32_t index, Bytes body) const noexcept {
        std::array<char, sizeof(Header) + chunk> buf;
        const Header hdr{magic, index, code, local, remote};
        std::memcpy(buf.data(), &hdr, sizeof(hdr));
        if (!body.empty())
            std::memcpy(buf.data() + sizeof(hdr), body.data(), body.size());
        send(fd, buf.data(), static_cast<int>(sizeof(hdr) + body.size()), 0);
    }
    // ACK a duplicate even after advancing to the next exchange. Do not
    // acknowledge future barriers until this side is at the same safe point.
    void receive(bool active, std::span<std::uint8_t> dest, bool& acked, bool& got) {
        for (int i = 0; i < 64; ++i) {
            std::array<char, sizeof(Header) + chunk> buf;
            const int n = recv(fd, buf.data(), static_cast<int>(buf.size()), 0);
            if (n < 0) {
                const auto e = WSAGetLastError();
                if (e == WSAEWOULDBLOCK || e == WSAECONNRESET)
                    break;
                if (e == WSAEMSGSIZE)
                    continue;
                throw std::runtime_error("control receive failed");
            }
            if (n < static_cast<int>(sizeof(Header)))
                continue;
            Header h{};
            std::memcpy(&h, buf.data(), sizeof(h));
            if (h.tag != magic || !h.from || (h.to != local && !(h.seq == 1 && !h.to)) ||
                (remote && h.from != remote))
                continue;
            if (!remote && h.seq == 1 && (h.code == Data || h.code == Ack))
                remote = h.from;
            if (!remote)
                continue;
            if (h.code == Leave && h.to == local) {
                left = true;
                break;
            }
            if (h.code == Ack && h.seq == seq && h.to == local)
                acked = true;
            if (h.code != Data)
                continue;
            if (h.seq == seq - 1 && h.seq)
                send_packet(Ack, h.seq, {});
            if (!active || h.seq != seq)
                continue;
            check(static_cast<size_t>(n) == sizeof(Header) + dest.size(),
                  "unexpected LAN message size");
            if (!dest.empty())
                std::memcpy(dest.data(), buf.data() + sizeof(Header), dest.size());
            got = true;
            send_packet(Ack, seq, {});
        }
    }
    void exchange(Bytes send_data, std::span<std::uint8_t> dest,
                  const std::function<void()>& pump) {
        check(send_data.size() <= chunk && dest.size() <= chunk, "invalid control size");
        bool acked = false, got = false;
        auto next = Clock::now();
        const auto deadline = next + 30s;
        while (!acked || !got) {
            const auto now = Clock::now();
            check(now < deadline, "LAN handshake or barrier timeout");
            check(!left, "peer left");
            if (now >= next) {
                send_packet(Data, seq, send_data);
                next = now + 15ms;
            }
            receive(true, dest, acked, got);
            if (!acked || !got) {
                if (pump)
                    pump();
                std::this_thread::sleep_for(1ms);
            }
        }
        ++seq;
    }
    template <class T>
    T swap(const T& value, const std::function<void()>& pump) {
        static_assert(std::is_trivially_copyable_v<T>);
        T other{};
        exchange({reinterpret_cast<const std::uint8_t*>(&value), sizeof(T)},
                 {reinterpret_cast<std::uint8_t*>(&other), sizeof(T)}, pump);
        return other;
    }
};

Room::Room(const RoomOptions& o) : link_(std::make_unique<Link>(o)) {
    link_->open();
}
Room::~Room() = default;
void Room::finish_poll() {
    bool ignored = false;
    link_->receive(false, {}, ignored, ignored);
}
void Room::poll() {
    finish_poll();
    check(!link_->left, "peer left");
}
std::uint64_t Room::session() const {
    auto& l = *link_;
    const bool host = l.settings.seat == 1;
    return (std::uint64_t(host ? l.local : l.remote) << 32) | (host ? l.remote : l.local);
}
void Room::negotiate(Boot& boot, Parameters& p, unsigned steps) {
    auto& l = *link_;
    const auto& o = l.settings;
    const bool host = o.seat == 1;
    boot.board.resize(2 * chip);
    if (host) {
        std::fill_n(boot.board.begin(), chip, 0xff);
        if (!o.nvram.empty()) {
            read_chip(o.nvram, boot.board.data());
            read_chip(o.nvram + ".sram.bin", boot.board.data() + chip);
        }
    }
    auto pump = [&] {
        if (boot.sink)
            boot.sink->pump();
    };
    const Hello mine{build_id(),
                     file_id(boot.config),
                     o.fixed_clock ? boot.rtc : static_cast<std::uint64_t>(std::time(nullptr)),
                     sum(boot.board),
                     boot.first,
                     steps,
                     o.difficulty,
                     p.delay[o.seat - 1],
                     p.runahead,
                     History::depth,
                     o.seat,
                     o.realtime};
    const auto peer = l.swap(mine, pump);
    check(mine.build == peer.build && mine.config == peer.config && mine.first == peer.first &&
              mine.steps == peer.steps && mine.rb == peer.rb && peer.seat == 3 - o.seat &&
              mine.paced == peer.paced,
          "build or session mismatch");
    const auto& owner = host ? mine : peer;
    check(owner.level >= 1 && owner.level <= 8 && peer.ra <= 3 && peer.delay <= 8,
          "invalid peer settings");
    boot.difficulty = owner.level;
    boot.rtc = owner.rtc;
    p.delay[2 - o.seat] = peer.delay;
    p.runahead = std::min(p.runahead, peer.ra);
    for (auto pos = 0u; pos < boot.board.size(); pos += chunk) {
        auto part = std::span(boot.board).subspan(pos, chunk);
        if (host)
            l.exchange(part, {}, pump);
        else
            l.exchange({}, part, pump);
    }
    check(sum(boot.board) == owner.battery, "NVRAM checksum mismatch");
    std::printf("LAN ready seat=%u D=%u/%u RA=%u difficulty=%u nvram=%016llx\n", o.seat, p.delay[0],
                p.delay[1], p.effective_ra(), boot.difficulty, owner.battery);
}
// A late correction may reveal a real load one or more steps behind
// the speculative frontier. Agree on the trigger before choosing a common
// comparison point. Neither side can request arbitrary future steps.
int Room::align_load(int marker, Load kind, int simulated, const std::function<void()>& pump) {
    const std::array<int, 3> local{marker, static_cast<int>(kind), simulated};
    const auto other = link_->swap(local, pump);
    check(other[0] == marker && other[1] == local[1], "different confirmed loading triggers");
    check(other[2] >= marker && other[2] <= marker + History::depth,
          "invalid peer prediction tail");
    const auto target = std::max(simulated, other[2]);
    std::fprintf(stderr, "load trigger=%d local=%d peer=%d target=%d\n", marker, simulated,
                 other[2], target);
    return target;
}

void Room::barrier(unsigned kind, int frame, std::uint64_t state, std::uint64_t inputs,
                   const Output& output, const std::function<void()>& pump) {
    auto peer = link_->swap(Point{state, inputs, output.ta, output.pcm, frame, kind}, pump);
    std::fprintf(stderr, "barrier=%u frame=%d state=%016llx peer=%016llx\n", kind, frame, state,
                 peer.state);
    check(peer.frame == frame && peer.kind == kind, "LAN boundary mismatch");
    check(peer.inputs == inputs, "confirmed inputs differ");
    check(peer.ta == output.ta, "confirmed draw commands differ");
    check(peer.pcm == output.pcm, "confirmed guest PCM differs");
    check(peer.state == state, "board memory or devices differ");
}
}  // namespace dream::netplay
