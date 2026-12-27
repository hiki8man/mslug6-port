#include "netplay/diagnostics/match_trace.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string_view>

#include "dream/log.h"
#include "dream/runtime/system.h"

#include "netplay/room.h"
#include "host/paths.h"
#include "rom/rom_setup.h"
#include <windows.h>

namespace dream::netplay {
namespace {
constexpr unsigned limit = 1000000;
constexpr unsigned format = 1;
constexpr unsigned magic = 0x41575452;

void check_trace(bool ok) {
    if (!ok)
        throw std::runtime_error("invalid or truncated netplay trace");
}
}  // namespace

MatchTrace::MatchTrace(const Boot& boot, const Parameters& params, unsigned seat,
                       const std::string& path)
    : boot_(boot), params_(params), seat_(seat), path_(path) {
    const auto* setting = std::getenv("DREAM_NETPLAY_TRACE");
    enabled_ = !path_.empty() || (log::enabled(log::Module::Netplay, log::Level::Error) &&
                                  (!setting || std::string_view(setting) != "0"));
}

MatchTrace::Batch* MatchTrace::append() noexcept {
    if (!enabled_)
        return nullptr;
    try {
        if (active_.size() == page_size) {
            // Compact complete batches only. Corrections replace earlier guesses
            // in the prefix. Replaying it also rebuilds the six live tickets.
            for (const auto& b : older_) {
                for (unsigned i = 0; i < b.count; ++i) {
                    const auto& e = b.events[i];
                    if (e.flags & preview)
                        continue;
                    if (e.type == GekkoLoadEvent) {
                        check_trace(e.frame >= -1 && e.frame < static_cast<int>(prefix_.size()));
                        prefix_.resize(static_cast<std::size_t>(e.frame + 1));
                    }
                    if (e.type == GekkoAdvanceEvent) {
                        check_trace(e.frame == static_cast<int>(prefix_.size()) &&
                                    prefix_.size() < limit);
                        prefix_.push_back(e.keys);
                    }
                }
            }
            older_.clear();
            older_.swap(active_);
        }
        if (active_.empty())
            active_.reserve(page_size);
        return &active_.emplace_back();
    } catch (...) {
        enabled_ = false;
        DREAM_LOG_WARN(Netplay, "Netplay trace disabled during capture");
        return nullptr;
    }
}

void MatchTrace::boundary(int frame) noexcept {
    if (auto* b = append()) {
        b->confirmed = frame;
        b->flags = fence;
    }
}

void MatchTrace::process(Driver& d, GekkoGameEvent* const* events, int count) {
    if (count <= 0 || !enabled_) {
        d.process(events, count);
        return;
    }
    if (static_cast<unsigned>(count) > max_events) {
        enabled_ = false;
        DREAM_LOG_WARN(Netplay, "Netplay trace batch too large");
    }
    auto* b = append();
    if (!b) {
        d.process(events, count);
        return;
    }
    b->confirmed = d.confirmed_;
    b->flags = incomplete | (d.lockstep_ ? locked : 0u);
    b->count = static_cast<unsigned>(count);
    for (unsigned i = 0; i < b->count; ++i) {
        const auto& e = *events[i];
        const auto& data = e.data;
        auto& r = b->events[i];
        r.type = static_cast<unsigned>(e.type);
        if (e.type == GekkoAdvanceEvent) {
            const auto& adv = data.adv;
            r.frame = adv.frame;
            r.flags = (adv.speculative ? preview : 0u) | (adv.rolling_back ? rollback : 0u);
            if (adv.input_len == sizeof(r.keys))
                std::memcpy(r.keys.data(), adv.inputs, sizeof(r.keys));
        } else if (e.type == GekkoLoadEvent) {
            r.frame = data.load.frame;
            r.flags = data.load.speculative ? preview : 0u;
        } else if (e.type == GekkoSaveEvent) {
            r.frame = data.save.frame;
            r.flags = data.save.speculative ? preview : 0u;
        }
    }
    const unsigned before = d.reused();
    try {
        d.process(events, count);
    } catch (...) {
        if (d.reused() != before || std::string_view(d.phase()) == "reuse")
            b->flags |= reuse;
        throw;
    }
    b->flags &= ~incomplete;
    if (d.reused() != before)
        b->flags |= reuse;
    b->hash = d.batch_hash_;
}

void MatchTrace::write(Machine& m, Result result, std::uint64_t final_hash) {
    if (!enabled_)
        throw std::runtime_error("trace recording unavailable");
    closed_ = true;
    std::filesystem::path file;
    if (path_.empty()) {
        static std::atomic<unsigned> seq{0};
        const auto dir = host::launcher ? host::launcher->logs : rom::executable_dir(nullptr) / "logs";
        std::filesystem::create_directories(dir);
        file = dir / ("netplay-" + std::to_string(GetCurrentProcessId()) + "-" +
                      std::to_string(std::chrono::system_clock::now().time_since_epoch().count()) +
                      "-" + std::to_string(++seq) + ".awtrace");
    } else {
        file = path_;
    }
    if (std::filesystem::exists(file))
        throw std::runtime_error("netplay trace output already exists");
    std::ofstream out(file, std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    const auto& c = boot_.adapter.compatibility;
    const auto raw = m.boot_inputs();
    out << magic << ' ' << format << ' ' << c.protocol << ' ' << c.core << ' ' << c.game << ' '
        << c.rules << ' ' << c.program_crc << ' ' << c.mode << ' ' << c.cartridge << ' '
        << c.patches << '\n';
    out << seat_ << ' ' << params_.delay[0] << ' ' << params_.delay[1] << ' '
        << params_.effective_ra() << ' ' << boot_.first << ' ' << boot_.rtc << ' ' << boot_.rules[0]
        << ' ' << boot_.rules[1] << ' ' << initial_ << ' ' << final_hash << ' '
        << static_cast<unsigned>(result) << ' ' << m.system().ctx.pc << ' '
        << m.system().spg.frames() << '\n';
    out << raw.size() << ' ' << prefix_.size() << ' ' << older_.size() + active_.size() << '\n';
    for (const auto& [f, p] : raw) {
        out << f << ' ' << p.buttons << ' ' << +p.rtrigger << ' ' << +p.ltrigger << ' ' << +p.joy_x
            << ' ' << +p.joy_y << ' ' << +p.joy2_x << ' ' << +p.joy2_y << '\n';
    }
    for (auto keys : prefix_) out << keys[0] << ' ' << keys[1] << '\n';
    for (const auto* page : {&older_, &active_}) {
        for (const auto& b : *page) {
            out << b.confirmed << ' ' << b.flags << ' ' << b.count << ' ' << b.hash << '\n';
            for (unsigned i = 0; i < b.count; ++i) {
                const auto& e = b.events[i];
                out << e.type << ' ' << e.flags << ' ' << e.frame << ' ' << e.keys[0] << ' '
                    << e.keys[1] << '\n';
            }
        }
    }
    out << magic << '\n';
    out.close();
    DREAM_LOG_INFO(Netplay, "Netplay trace saved seat=%u prefix=%zu batches=%zu status=%u", seat_,
                   prefix_.size(), older_.size() + active_.size(), static_cast<unsigned>(result));
}

void MatchTrace::failure(Machine& m, std::string_view reason) noexcept {
    if (closed_ || !enabled_ || reason == "peer left" || reason == "local player left")
        return;
    try {
        const bool guest = reason == "fault" || reason == "unexpected guest exception";
        write(m, guest ? Result::GuestFault : Result::Interrupted, 0);
    } catch (...) {
        DREAM_LOG_WARN(Netplay, "Could not write diagnostic trace");
    }
}

void MatchTrace::finish(Machine& m, std::uint64_t hash) {
    if (!path_.empty())
        write(m, Result::Complete, hash);
}

// Rebuild process-local tickets and SDK pointer fields; never deserialize
// machine memory. The real driver executes the same held/ready batch edges.
void MatchTrace::dispatch(Driver& d, const Batch& b) {
    if (b.flags & fence) {
        check_trace(d.frame() == b.confirmed);
        d.confirm(b.confirmed);
        d.history_.trim();
        return;
    }
    d.confirm(b.confirmed);
    d.lockstep((b.flags & locked) != 0);
    d.allow_reuse_ = (b.flags & reuse) != 0;
    std::array<GekkoGameEvent, max_events> events{};
    std::array<GekkoGameEvent*, max_events> pointers{};
    std::array<Ticket, max_events> tickets{};
    std::array<Inputs, max_events> keys{};
    unsigned length = 0, checksum = 0;
    for (unsigned i = 0; i < b.count; ++i) {
        const auto& e = b.events[i];
        auto& ev = events[i];
        pointers[i] = &ev;
        ev.type = static_cast<GekkoGameEventType>(e.type);
        const bool speculative = (e.flags & preview) != 0;
        auto* data = reinterpret_cast<unsigned char*>(&tickets[i]);
        if (ev.type == GekkoAdvanceEvent) {
            keys[i] = e.keys;
            ev.data.adv = {e.frame,
                           sizeof(Inputs),
                           reinterpret_cast<unsigned char*>(keys[i].data()),
                           (e.flags & rollback) != 0,
                           false,
                           speculative};
        } else if (ev.type == GekkoLoadEvent) {
            tickets[i] = d.history_.ticket_for_replay(e.frame);
            ev.data.load = {e.frame, sizeof(Ticket), data, speculative};
        } else {
            ev.data.save = {e.frame, false, speculative, &checksum, &length, data};
        }
    }
    const unsigned reused_before = d.reused();
    d.process(pointers.data(), static_cast<int>(b.count));
    if (!(b.flags & incomplete) &&
        (d.batch_hash_ != b.hash || (d.reused() != reused_before) != bool(b.flags & reuse))) {
        std::fprintf(stderr, "netplay trace mismatch at frame %d\n", d.frame());
        throw std::runtime_error("netplay trace output or reuse mismatch");
    }
}

int MatchTrace::replay(const std::filesystem::path& file, Boot boot, SessionProfile& profile,
                       const ProbeFactory& make_probe) {
    check_trace(std::filesystem::is_regular_file(file) &&
                std::filesystem::file_size(file) <= 96u * 1024 * 1024);
    std::ifstream in(file, std::ios::binary);
    unsigned tag{}, version{}, seat{}, status{}, pc{}, pads{}, frames{}, count{};
    std::uint64_t initial{}, final_hash{}, vblank{};
    Compatibility c{};
    Parameters params{};
    in >> tag >> version >> c.protocol >> c.core >> c.game >> c.rules >> c.program_crc >> c.mode >>
        c.cartridge >> c.patches;
    check_trace(in && tag == magic && version == format);
    require_compatible(boot.adapter.compatibility, c);
    in >> seat >> params.delay[0] >> params.delay[1] >> params.runahead >> boot.first >> boot.rtc >>
        boot.rules[0] >> boot.rules[1] >> initial >> final_hash >> status >> pc >> vblank >> pads >>
        frames >> count;
    check_trace(in && seat >= 1 && seat <= 2 &&
                status <= static_cast<unsigned>(Result::GuestFault) && boot.first > 0 &&
                boot.first <= limit && pads <= limit && frames <= limit && count <= page_size * 2 &&
                RoomOptions(boot.adapter.rules).accepts(boot.rules) &&
                params.effective_ra() == params.runahead);
    std::vector<Machine::BootInput> cold(pads);
    for (auto& [f, p] : cold) {
        unsigned r{}, l{}, x{}, y{}, x2{}, y2{};
        in >> f >> p.buttons >> r >> l >> x >> y >> x2 >> y2;
        check_trace(in && f < boot.first && (r | l | x | y | x2 | y2) <= 255);
        p.rtrigger = static_cast<std::uint8_t>(r);
        p.ltrigger = static_cast<std::uint8_t>(l);
        p.joy_x = static_cast<std::uint8_t>(x);
        p.joy_y = static_cast<std::uint8_t>(y);
        p.joy2_x = static_cast<std::uint8_t>(x2);
        p.joy2_y = static_cast<std::uint8_t>(y2);
    }
    std::vector<Inputs> prefix(frames);
    for (auto& keys : prefix) {
        in >> keys[0] >> keys[1];
        check_trace(in && (keys[0] | keys[1]) <= 0x1ffff);
    }
    std::vector<Batch> batches(count);
    for (unsigned n = 0; n < count; ++n) {
        auto& b = batches[n];
        in >> b.confirmed >> b.flags >> b.count >> b.hash;
        check_trace(in && b.confirmed >= -1 && b.confirmed <= static_cast<int>(limit) &&
                    b.count <= max_events && !(b.flags & ~(locked | reuse | fence | incomplete)) &&
                    ((b.flags & fence) ? b.count == 0 && b.flags == fence : b.count > 0) &&
                    (!(b.flags & incomplete) || (n + 1 == count && status)));
        for (unsigned i = 0; i < b.count; ++i) {
            auto& e = b.events[i];
            in >> e.type >> e.flags >> e.frame >> e.keys[0] >> e.keys[1];
            check_trace(in && e.type <= GekkoLoadEvent && e.flags <= (preview | rollback) &&
                        e.frame >= -1 && e.frame <= static_cast<int>(limit) + 3 &&
                        (e.keys[0] | e.keys[1]) <= 0x1ffff);
        }
    }
    in >> tag;
    check_trace(in && tag == magic);
    in >> std::ws;
    check_trace(in.eof());
    Machine m(profile);
    unsigned cursor = 0;
    const bool fault = status == static_cast<unsigned>(Result::GuestFault);
    try {
        m.start(boot, cold);
        if (initial && m.state_hash() != initial)
            throw std::runtime_error("trace boot state mismatch");
        Driver driver(m, make_probe ? make_probe(m.system()) : UploadProbe{}, {});
        for (auto& keys : prefix) {
            GekkoGameEvent e{};
            e.type = GekkoAdvanceEvent;
            e.data.adv = {driver.frame() + 1,
                          sizeof(Inputs),
                          reinterpret_cast<unsigned char*>(keys.data()),
                          false,
                          false,
                          false};
            auto* next = &e;
            driver.process(&next, 1);
        }
        for (; cursor < count; ++cursor) dispatch(driver, batches[cursor]);
        if (fault)
            throw std::runtime_error("recorded guest fault did not recur");
        if (status == static_cast<unsigned>(Result::Complete) && m.state_hash() != final_hash)
            throw std::runtime_error("trace final state mismatch");
        std::printf(
            "TRACE %s seat=%u D=%u/%u RA=%u prefix=%u batches=%u frame=%d reused=%u previews=%u\n",
            status ? "INTERRUPTED" : "PASS", seat, params.delay[0], params.delay[1],
            params.runahead, frames, count, driver.frame(), driver.reused(), driver.previews());
        DREAM_LOG_INFO(Netplay, "Trace replay seat=%u batches=%u frame=%d complete=%d", seat, count,
                       driver.frame(), !status);
    } catch (const std::exception& ex) {
        const std::string_view reason = ex.what();
        if (!fault || (reason != "fault" && reason != "unexpected guest exception") ||
            m.system().ctx.pc != pc || m.system().spg.frames() != vblank ||
            (count && cursor + 1 != count))
            throw;
        std::printf("TRACE REPRODUCED seat=%u pc=0x%08x vblank=%llu batch=%u\n", seat, pc, vblank,
                    cursor);
        DREAM_LOG_INFO(Netplay, "Trace reproduced guest fault pc=0x%08x vblank=%llu batch=%u", pc,
                       vblank, cursor);
    }
    return 0;
}
}  // namespace dream::netplay
