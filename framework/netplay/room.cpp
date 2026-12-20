#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <random>
#include <stdexcept>
#include <thread>
#include <vector>

#include "netplay/lobby.h"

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
constexpr unsigned max_control = 1024;
constexpr unsigned max_input = 4096;
constexpr std::uint32_t magic = 0x324e5741;
enum Code : std::uint32_t {
    Data = 1,
    Ack,
    Leave,
    Review,
    Start,
    StartAck,
    Probe,
    PlayInput,
    Ping,
    Pong
};
struct Header {
    std::uint32_t tag, seq, code, from, to;
};
struct Hello {
    std::uint64_t build, config, rtc;
    std::uint32_t first, steps, level, delay, ra, rb, seat, paced;
    std::uint32_t blood, revision;
};
struct Offer {
    Header header;
    std::uint32_t seen;
    std::uint64_t build, config;
    std::uint32_t delay, ra, level, blood, ready, revision, rb, paced;
};
struct Point {
    std::uint64_t state, inputs, ta, pcm;
    std::int32_t frame;
    std::uint32_t kind;
};
static_assert(sizeof(Header) == 20 && sizeof(Hello) == 64 && sizeof(Point) == 40);
static_assert(sizeof(Offer) == 72);
void check(bool ok, const char* reason) {
    if (!ok)
        throw std::runtime_error(reason);
}
unsigned room_ra(unsigned delay, unsigned ra) {
    check(delay <= 8 && ra <= 3, "invalid P2P settings");
    return std::min(delay, ra);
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
std::uint64_t executable_id() {
    std::wstring name(32768, 0);
    auto n = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    check(n && n < name.size(), "cannot identify executable");
    name.resize(n);
    return file_id(name);
}
std::uint64_t build_id() {
    static const auto id = executable_id();
    return id;
}
std::uint64_t config_id(const std::string& path) {
    return path.empty() ? build_id() : file_id(path);
}
}  // namespace

struct Room::Link {
    RoomOptions settings;
    SOCKET fd = INVALID_SOCKET;
    std::deque<std::vector<char>> inputs;
    std::uint32_t local = std::random_device{}() | 1u, remote = 0, seq = 1;
    // Nonzero only for a room promoted from an interactive review.
    std::uint32_t revision = 0;
    std::uint64_t reviewed_config = 0;
    Parameters reviewed{};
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
    void open(bool lobby) {
        const auto& o = settings;
        check(lobby || o.ready, "both players must opt in with --ready");
        check(o.seat == 1 || o.seat == 2, "invalid P2P seat");
        check(o.port >= 1024 && o.port <= (lobby ? 65535u : 65534u) && o.lag <= 250 &&
                  o.difficulty >= 1 && o.difficulty <= 8 && o.wait_ms <= 10000 && o.volume <= 100,
              "invalid P2P settings");
        sockaddr_in peer{}, here{};
        here.sin_family = peer.sin_family = AF_INET;
        // Only the scripted pair needs a known guest port. A lobby host learns
        // the guest's actual source endpoint from the echoed offer.
        const auto guest_port = lobby ? 0u : o.port + 1;
        here.sin_port = htons(static_cast<unsigned short>(o.seat == 1 ? o.port : guest_port));
        peer.sin_port = htons(static_cast<unsigned short>(o.seat == 1 ? guest_port : o.port));
        const bool await_guest = lobby && o.seat == 1;
        if (!await_guest) {
            check(InetPtonA(AF_INET, o.peer.c_str(), &peer.sin_addr) == 1,
                  "expected peer IPv4 address");
            const auto ip = ntohl(peer.sin_addr.s_addr);
            check(ip && ip < 0xe0000000u, "expected unicast IPv4 address");
            if (ip == INADDR_LOOPBACK)
                here.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        }
        // Bind and retain ownership in one step. Never probe a port, close it,
        // and race another process for it when the match starts.
        const auto bind_here = [&] {
            fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            const BOOL exclusive = TRUE;
            check(fd != INVALID_SOCKET &&
                      !setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
                                  reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)),
                  "cannot open UDP port");
            return bind(fd, reinterpret_cast<sockaddr*>(&here), sizeof(here)) == 0;
        };
        if (!bind_here()) {
            const auto error = WSAGetLastError();
            check(await_guest && (error == WSAEADDRINUSE || error == WSAEACCES),
                  "cannot open UDP port");
            closesocket(fd);
            here.sin_port = 0;  // Ask the OS to allocate an available ephemeral port.
            check(bind_here(), "cannot open UDP port");
        }
        if (await_guest) {
            int len = sizeof(here);
            check(!getsockname(fd, reinterpret_cast<sockaddr*>(&here), &len) && here.sin_port,
                  "cannot open UDP port");
            settings.port = ntohs(here.sin_port);
        }
        u_long on = 1;
        check((await_guest || !connect(fd, reinterpret_cast<sockaddr*>(&peer), sizeof(peer))) &&
                  !ioctlsocket(fd, FIONBIO, &on),
              "cannot open UDP port");
    }
    int send_packet(Code code, std::uint32_t index, Bytes body) const noexcept {
        std::array<char, sizeof(Header) + max_input> buf;
        const Header hdr{magic, index, code, local, remote};
        std::memcpy(buf.data(), &hdr, sizeof(hdr));
        if (!body.empty())
            std::memcpy(buf.data() + sizeof(hdr), body.data(), body.size());
        return send(fd, buf.data(), static_cast<int>(sizeof(hdr) + body.size()), 0);
    }
    // ACK a duplicate even after advancing to the next exchange. Do not
    // acknowledge future barriers until this side is at the same safe point.
    void receive(bool active, std::span<std::uint8_t> dest, bool& acked, bool& got) {
        for (int i = 0; i < 64; ++i) {
            std::array<char, sizeof(Header) + max_input> buf;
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
            if (h.tag != magic || !h.from || (remote && h.from != remote))
                continue;
            // A direct CLI connection skips lobby review. Exchange nonces
            // before accepting a Hello so a delayed first datagram from a
            // previous match on these ports cannot bind the new connection.
            if (!remote && h.seq == 1 && !h.to && h.code == Probe &&
                n == static_cast<int>(sizeof(Header))) {
                const Header reply{magic, 1, Probe, local, h.from};
                send(fd, reinterpret_cast<const char*>(&reply), sizeof(reply), 0);
                continue;
            }
            if (h.to != local)
                continue;
            if (!remote && h.seq == 1 && (h.code == Probe || h.code == Data))
                remote = h.from;
            if (!remote)
                continue;
            // Gekko handles delivery and ordering itself. Preserve packets
            // that arrive while the main loop is inside a load barrier.
            if (h.code == PlayInput) {
                if (n > static_cast<int>(sizeof(Header)) && inputs.size() < 256)
                    inputs.emplace_back(buf.data() + sizeof(Header), buf.data() + n);
                continue;
            }
            if (h.code == Leave) {
                left = true;
                break;
            }
            // Keep acknowledging the handoff even after the guest has started
            // negotiating. The host may have missed its first acknowledgement.
            if (revision && settings.seat == 2 && h.code == Start)
                send_packet(StartAck, h.seq, {});
            if (h.code == Ack && h.seq == seq)
                acked = true;
            if (h.code != Data)
                continue;
            if (h.seq == seq - 1 && h.seq)
                send_packet(Ack, h.seq, {});
            if (!active || h.seq != seq)
                continue;
            check(static_cast<size_t>(n) == sizeof(Header) + dest.size(),
                  "unexpected P2P message size");
            if (!dest.empty())
                std::memcpy(dest.data(), buf.data() + sizeof(Header), dest.size());
            got = true;
            send_packet(Ack, seq, {});
        }
    }
    void exchange(Bytes send_data, std::span<std::uint8_t> dest,
                  const std::function<void()>& pump) {
        check(send_data.size() <= max_control && dest.size() <= max_control, "invalid control size");
        bool acked = false, got = false;
        auto next = Clock::now();
        const auto deadline = next + 30s;
        while (!acked || !got) {
            const auto now = Clock::now();
            check(now < deadline, "P2P handshake or barrier timeout");
            check(!left, "peer left");
            if (now >= next) {
                if (remote)
                    send_packet(Data, seq, send_data);
                else
                    send_packet(Probe, seq, {});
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

// Each update carries the complete review. The host's revision invalidates
// old Ready messages even when the host changes a setting back. Each seat's
// serial also orders cancellations within a single revision.
struct Lobby::Impl {
    std::unique_ptr<Room> room;
    Room::Link& link;
    LobbyState state;
    const bool host;
    std::uint32_t serial = 1, seen = 0;
    bool starting = false;
    Clock::time_point last = Clock::now(), next{};

    // Ping numbers never enter the review/Ready sequence. Keep enough send
    // times for a reply to span several polls or the loss of a later probe.
    static constexpr auto interval = 500ms;
    static constexpr auto expiry = 1500ms;
    std::array<Clock::time_point, expiry / interval> probes{};
    std::uint32_t sent_ping = 0, last_pong = 0;
    Clock::time_point next_ping{}, sampled{};

    Impl(const RoomOptions& o, const Parameters& params, const std::string& config)
        : room(new Room(o, true)), link(*room->link_), host(o.seat == 1) {
        link.reviewed_config = config_id(config);
        link.revision = host ? 1 : 0;
        state.port = link.settings.port;
        if (host) {
            state.delay = params.delay[0];
            state.ra = room_ra(state.delay, params.runahead);
            state.difficulty = o.difficulty;
            state.blood = o.blood;
        }
    }

    void probe(Clock::time_point now) {
        if (state.rtt_ms && now - sampled >= expiry)
            state.rtt_ms.reset();
        if (!link.remote || starting || now < next_ping)
            return;
        next_ping = now + interval;
        ++sent_ping;
        probes[sent_ping % probes.size()] = now;
        link.send_packet(Ping, sent_ping, {});
    }

    void pong(std::uint32_t seq) {
        if (seq <= last_pong || seq > sent_ping || sent_ping - seq >= probes.size())
            return;
        const auto now = Clock::now();
        const auto elapsed = now - probes[seq % probes.size()];
        if (elapsed >= expiry)
            return;
        last_pong = seq;
        sampled = now;
        state.rtt_ms =
            static_cast<unsigned>(std::chrono::round<std::chrono::milliseconds>(elapsed).count());
    }

    void changed() {
        ++serial;
        next = {};
    }

    Offer offer(Code code, std::uint32_t to) const {
        return {{magic, serial, code, link.local, to},
                seen,
                build_id(),
                link.reviewed_config,
                state.delay,
                state.ra,
                state.difficulty,
                state.blood,
                state.local_ready,
                link.revision,
                History::depth,
                link.settings.realtime};
    }

    bool accept(const Offer& p, sockaddr_in& source) {
        const auto& h = p.header;
        if (!h.seq || h.seq < seen || (h.code != Review && (host || h.code != Start)))
            return false;
        if (host && !link.remote) {
            // A stale probe cannot claim the second seat. Require an echo of
            // this host's nonce from the guest's bound control port.
            if (!h.to) {
                const auto reply = offer(Review, h.from);
                sendto(link.fd, reinterpret_cast<const char*>(&reply), sizeof(reply), 0,
                       reinterpret_cast<const sockaddr*>(&source), sizeof(source));
                return false;
            }
        }
        if (h.to != link.local)
            return false;
        check(p.build == build_id() && p.config == link.reviewed_config && p.rb == History::depth &&
                  p.paced == static_cast<std::uint32_t>(link.settings.realtime),
              "build or session mismatch");
        check(p.delay <= 8 && p.ra <= 3 && p.ra <= p.delay && p.level >= 1 && p.level <= 8 &&
                  p.blood <= 1 && p.ready <= 1 && p.revision,
              "invalid peer settings");
        if (!link.remote) {
            if (host) {
                check(!connect(link.fd, reinterpret_cast<const sockaddr*>(&source), sizeof(source)),
                      "cannot open UDP port");
            }
            link.remote = h.from;
            state.connected = true;
        }
        if (h.seq != seen)
            next = {};
        seen = h.seq;
        last = Clock::now();
        if (!host && link.revision != p.revision) {
            link.revision = p.revision;
            state.delay = p.delay;
            state.ra = p.ra;
            state.difficulty = p.level;
            state.blood = p.blood != 0;
            state.local_ready = false;
            changed();
        }
        state.peer_ready = p.ready && link.revision == p.revision && state.delay == p.delay &&
                           state.ra == p.ra && state.difficulty == p.level &&
                           state.blood == (p.blood != 0);
        if (!state.peer_ready)
            starting = false;

        // A guest can cancel while Start is in flight. Only commit if the
        // host observed this exact Ready and both reviewed the same rules.
        if (!host && h.code == Start && p.seen == serial && state.local_ready && state.peer_ready) {
            link.send_packet(StartAck, h.seq, {});
            return true;
        }
        return false;
    }

    bool advance() {
        for (int i = 0; i < 32; ++i) {
            Offer p{};
            sockaddr_in source{};
            int length = sizeof(source);
            auto* buf = reinterpret_cast<char*>(&p);
            const int n = host && !link.remote
                              ? recvfrom(link.fd, buf, sizeof(p), 0,
                                         reinterpret_cast<sockaddr*>(&source), &length)
                              : recv(link.fd, buf, sizeof(p), 0);
            if (n < 0) {
                const int error = WSAGetLastError();
                if (error == WSAEWOULDBLOCK || error == WSAECONNRESET)
                    break;
                if (error == WSAEMSGSIZE)
                    continue;
                throw std::runtime_error("control receive failed");
            }
            const auto& h = p.header;
            if (n < static_cast<int>(sizeof(Header)) || h.tag != magic || !h.from ||
                (link.remote && link.remote != h.from))
                continue;
            if (link.remote && h.to == link.local && n == static_cast<int>(sizeof(Header))) {
                // Both nonces and the connected UDP endpoint must match.
                // Probes never extend the review timeout or confirm a start.
                if (h.code == Ping && h.seq)
                    link.send_packet(Pong, h.seq, {});
                if (h.code == Pong)
                    pong(h.seq);
                if (h.code == Leave) {
                    link.left = true;
                    throw std::runtime_error("peer left");
                }
                if (host && starting && h.code == StartAck && h.seq == serial)
                    return true;
            }
            if (n == static_cast<int>(sizeof(p)) && accept(p, source))
                return true;
        }
        if (host && !link.remote)
            return false;
        const auto now = Clock::now();
        check(now - last < 10s, "P2P lobby timeout");
        if (now >= next) {
            starting = host && state.local_ready && state.peer_ready;
            const auto msg = offer(starting ? Start : Review, link.remote);
            send(link.fd, reinterpret_cast<const char*>(&msg), sizeof(msg), 0);
            next = now + 100ms;
        }
        probe(now);
        return false;
    }
};

Lobby::Lobby(const RoomOptions& o, const Parameters& p, const std::string& config)
    : impl_(std::make_unique<Impl>(o, p, config)) {}
Lobby::~Lobby() = default;
const LobbyState& Lobby::state() const {
    return impl_->state;
}
void Lobby::set_rules(unsigned difficulty, bool blood, unsigned delay, unsigned ra) {
    auto& l = *impl_;
    auto& s = l.state;
    if (!l.room || !l.host || s.local_ready)
        return;
    check(difficulty >= 1 && difficulty <= 8, "invalid P2P settings");
    ra = room_ra(delay, ra);
    if (difficulty == s.difficulty && blood == s.blood && delay == s.delay && ra == s.ra)
        return;
    s.difficulty = difficulty;
    s.blood = blood;
    s.delay = delay;
    s.ra = ra;
    s.peer_ready = false;
    ++l.link.revision;
    l.changed();
}
void Lobby::ready(bool value) {
    auto& l = *impl_;
    if (!l.room || !l.state.connected || l.starting || l.state.local_ready == value)
        return;
    l.state.local_ready = value;
    l.changed();
}
std::unique_ptr<Room> Lobby::poll(unsigned timeout_ms) {
    auto& l = *impl_;
    if (!l.room)
        return {};
    // Wake the UI as soon as the peer replies. A fixed sleep between polls
    // otherwise adds at least one whole menu tick to the displayed RTT.
    if (timeout_ms) {
        fd_set readable{};
        FD_SET(l.link.fd, &readable);
        timeval timeout{static_cast<long>(timeout_ms / 1000),
                        static_cast<long>(timeout_ms % 1000 * 1000)};
        check(select(0, &readable, nullptr, nullptr, &timeout) != SOCKET_ERROR, "UDP wait failed");
    }
    if (!l.advance())
        return {};
    l.link.settings.difficulty = l.state.difficulty;
    l.link.settings.blood = l.state.blood;
    l.link.settings.ready = true;
    l.link.reviewed = {{l.state.delay, l.state.delay}, l.state.ra};
    return std::move(l.room);
}

Room::Room(const RoomOptions& o) : Room(o, false) {}
Room::Room(const RoomOptions& o, bool lobby) : link_(std::make_unique<Link>(o)) {
    link_->open(lobby);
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
bool Room::send_input(std::span<const char> data) {
    check(link_->remote && !data.empty() && data.size() <= max_input, "invalid Gekko packet");
    if (link_->send_packet(PlayInput, 0,
                           {reinterpret_cast<const std::uint8_t*>(data.data()), data.size()}) >= 0)
        return true;
    const auto error = WSAGetLastError();
    if (error == WSAEWOULDBLOCK)
        return false;
    check(error == WSAECONNRESET, "UDP send failed");
    return true;
}
unsigned Room::take_input(std::span<char> dest) {
    auto& queue = link_->inputs;
    if (queue.empty())
        return 0;
    const auto& packet = queue.front();
    const auto size = static_cast<unsigned>(packet.size());
    check(size <= dest.size(), "Gekko receive buffer too small");
    std::memcpy(dest.data(), packet.data(), size);
    queue.pop_front();
    return size;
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
    // The caller's initial defaults can predate several rule changes. Only
    // the scripted driver lets each player request their own timing.
    if (l.revision)
        p = l.reviewed;
    // Each peer creates a fresh AW board locally. The cold-boot barrier
    // checks the resulting machine state before the first network step.
    auto pump = [&] {
        if (boot.sink)
            boot.sink->pump();
    };
    const Hello mine{build_id(),
                     config_id(boot.config),
                     o.fixed_clock ? boot.rtc : static_cast<std::uint64_t>(std::time(nullptr)),
                     boot.first,
                     steps,
                     o.difficulty,
                     p.delay[o.seat - 1],
                     p.runahead,
                     History::depth,
                     o.seat,
                     o.realtime,
                     o.blood,
                     l.revision};
    const auto peer = l.swap(mine, pump);
    check(mine.build == peer.build && mine.config == peer.config && mine.first == peer.first &&
              mine.steps == peer.steps && mine.rb == peer.rb && peer.seat == 3 - o.seat &&
              mine.paced == peer.paced && mine.revision == peer.revision,
          "build or session mismatch");
    const auto& owner = host ? mine : peer;
    check(
        owner.level >= 1 && owner.level <= 8 && owner.blood <= 1 && peer.ra <= 3 && peer.delay <= 8,
        "invalid peer settings");
    if (l.revision) {
        check(mine.config == l.reviewed_config && mine.level == peer.level &&
                  mine.blood == peer.blood && mine.delay == peer.delay && mine.ra == peer.ra,
              "settings changed after ready");
    } else {
        p.delay[2 - o.seat] = peer.delay;
        p.runahead = std::min(p.runahead, peer.ra);
    }
    boot.difficulty = owner.level;
    boot.blood = owner.blood != 0;
    boot.rtc = owner.rtc;
    std::printf("LAN ready seat=%u D=%u/%u RA=%u difficulty=%u nvram=fresh blood=%u\n", o.seat,
                p.delay[0], p.delay[1], p.effective_ra(), boot.difficulty, owner.blood);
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
