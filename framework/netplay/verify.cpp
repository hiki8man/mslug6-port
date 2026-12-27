#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "dream/log.h"
#include "dream/runtime/system.h"

#include "boot/boot.h"
#include "host/paths.h"
#include "netplay/diagnostics/match_trace.h"
#include "netplay/driver.h"
#include "netplay/headless.h"
#include "netplay/input.h"
#include "netplay/loopback.h"
#include "netplay/peer_health.h"
#include "netplay/room.h"
#include "netplay/session_profile.h"
#include "netplay/timing.h"
#include <gekko_time_sync.h>
#ifdef DREAM_WITH_RENDERER
#include "netplay/lobby_window.h"
#endif

namespace dream::netplay {
namespace {
using Clock = std::chrono::steady_clock;
constexpr auto full = Checkpoint::Scope::Full;
struct Session {
    GekkoSession* raw = nullptr;
    ~Session() {
        if (raw)
            gekko_destroy(&raw);
    }
};
bool player_left(std::string_view why) {
    return why == "local player left" || why == "peer left";
}
void require(bool valid, const char* reason) {
    if (!valid) {
        // Keep user-supplied option values and paths out of the support log.
        DREAM_LOG_ERROR(Netplay, "%s", reason);
        throw std::runtime_error(reason);
    }
}
void compare(const Checkpoint::Image& a, const Checkpoint::Image& b, int frame) {
    if (*a == *b)
        return;
    DREAM_LOG_ERROR(Rollback, "Full memory/device comparison failed frame=%d", frame);
    const auto pos = std::mismatch(a->begin(), a->end(), b->begin(), b->end());
    std::fprintf(stderr, "frame=%d first differing byte=%zu sizes=%zu/%zu\n", frame,
                 static_cast<std::size_t>(pos.first - a->begin()), a->size(), b->size());
    throw std::runtime_error("full memory/device comparison failed");
}
unsigned number(const char* text) {
    unsigned n{};
    const auto end = text + std::strlen(text);
    const auto r = std::from_chars(text, end, n);
    require(r.ec == std::errc{} && r.ptr == end && n <= 1000000, "invalid numeric argument");
    return n;
}

// Independent oracle. Exercise wrong predictions before returning to the
// exact same starting state. Replay without a write barrier or runahead.
double check_group(Machine& machine, const UploadProbe& probe, const Checkpoint::Image& before,
                   const std::vector<Step>& group) {
    const auto after = machine.capture(full);
    machine.restore(before, full);
    History test(machine.system().memory, probe);
    auto start = test.reset(group.front().frame - 1, machine.capture());
    for (auto step : group) {
        step.keys[1] ^= maple::kA;
        test.begin();
        machine.advance(step.frame, step.keys);
        test.commit(machine.capture());
    }
    auto t = Clock::now();
    machine.restore(test.rewind(start));
    const auto undo = Clock::now() - t;
    compare(before, machine.capture(full), start.frame);
    t = Clock::now();
    for (auto step : group)
        require(machine.advance(step.frame, step.keys) == step.output, "TA or PCM replay mismatch");
    const auto total = undo + (Clock::now() - t);
    compare(after, machine.capture(full), group.back().frame);
    return std::chrono::duration<double, std::milli>(total).count();
}

// Test both wires even without a private input recording.
std::uint32_t sample(LocalInput& source, Machine& m, unsigned vf, int seat, bool pulse,
                     OutputSink* sink = nullptr) {
    if (sink && !pulse && !m.has_recording())
        return source.sample(static_cast<int>(vf), false, [&] { return sink->input(); });
    return source.sample(static_cast<int>(vf), !pulse, [&] {
        auto keys = m.recorded(vf)[seat];
        if (pulse) {
            // Synthesizing live controls turns the combined sample into raw
            // input. A plain recording has already passed through SOCD.
            if (seat == 0)
                keys ^= vf % 6 < 3 ? 0x84u : 0x40u;
            else
                keys = vf % 8 < 4 ? 0x44u : 0x80u;
        }
        return keys;
    });
}

std::uint64_t input_digest(std::uint64_t hash, Inputs keys) {
    for (auto held : keys) hash = (hash ^ held) * 1099511628211ull;
    return hash;
}

void report_check(int frame, std::uint64_t state, std::uint64_t inputs, const Output& sum) {
    std::printf("CHECK frame=%d state=%016llx inputs=%016llx TA=%016llx PCM=%016llx\n", frame,
                state, inputs, sum.ta, sum.pcm);
}

void play_pair(Machine& m, const UploadProbe& probe, unsigned first, unsigned steps,
               const RoomOptions& pair, const Parameters& params, bool pulse, Room* room,
               MatchTrace* trace = nullptr) {
    const int seat = static_cast<int>(pair.seat) - 1;
    UdpPair link(pair.port, seat, pair.network, room);
    Session session;
    require(gekko_create(&session.raw, GekkoGameSession), "Gekko creation failed");
    auto* g = session.raw;
    auto config = session_config();
    gekko_start(g, &config);
    gekko_net_adapter_set(g, &link.adapter);
    PeerHealth health;
    unsigned timeout = PeerHealth::timeout_ms;
    gekko_set_disconnect_timeout(g, timeout);
    for (int i = 0; i < 2; ++i) {
        const int handle = i == seat ? gekko_add_actor(g, GekkoLocalPlayer, nullptr)
                                     : gekko_add_actor(g, GekkoRemotePlayer, &link.address);
        require(handle == i, "invalid Gekko seat");
    }
    const auto ra = static_cast<unsigned char>(params.effective_ra());
    DREAM_LOG_INFO(Netplay, "Session start seat=%u D=%u RA=%u first=%u realtime=%d", pair.seat,
                   params.delay[seat], static_cast<unsigned>(ra), first, pair.realtime);
    unsigned char active_ra = 0;
    auto set_ra = [&](unsigned char value) {
        gekko_set_runahead(g, value);
        active_ra = value;
    };
    gekko_set_local_delay(g, seat, static_cast<unsigned char>(params.delay[seat]));
    set_ra(ra);
    gekko_set_input_prediction_window(g, 0);
    if (pair.realtime)
        gekko_set_time_sync(g, 2000);
    // Only the unconfirmed tail may change. Never emit its audio or take a
    // fence on a forecast. Corrections overwrite both the input and marker.
    std::array<Step, History::depth + 2> tail{};
    auto at = [&](int n) -> Step& { return tail[static_cast<unsigned>(n) % tail.size()]; };
    // Capture while the banks and device pages still describe this exact step.
    // The observer also runs on corrected/reused steps, never on runahead.
    static_assert(History::depth + 2 < Room::check_interval);
    int pending_frame = -1;
    std::uint64_t pending_state = 0;
    Driver driver(m, probe, [&](const Step& step) {
        at(step.frame) = step;
        if (Room::check_due(step.frame)) {
            pending_frame = step.frame;
            pending_state = driver.history().fingerprint();
        }
    });
    LocalInput source;
    bool started = false;
    LoadGate loads;
    int sampled = -1, confirmed = -1, consumed = -1;
    unsigned barriers = 0, locked = 0, slowdowns = 0;
    const int last = static_cast<int>(steps) - 1;
    auto progress = Clock::now(), deadline = progress;
    Gekko::TimeSyncClock pacing;
    pacing.Reset();
    InputQuality quality;
    // Gekko reports zero idle time once an actor has disconnected. Retain
    // the last timing sample to distinguish link silence from a game fault.
    unsigned sampled_idle_ms = 0;
    bool warned = false;
    auto observe = [&](bool failed) {
        GekkoPeerInputStats peer{};
        gekko_peer_input_stats(g, 1 - seat, &peer);
        quality.observe(Clock::now(), peer, failed);
    };
    Output sum;
    std::uint64_t inputs = 0;
    TimingDisplay timing;
    auto publish_timing = [&] {
        if (!started)
            return;
        const auto now = Clock::now();
        if (!timing.due(now))
            return;
        GekkoNetworkStats net{};
        GekkoRollbackStats rb{};
        gekko_network_stats(g, 1 - seat, &net);
        gekko_rollback_stats(g, &rb);
        DREAM_LOG_DEBUG(Netplay,
                        "Timing confirmed=%d RTT_ms=%.1f jitter_ms=%.1f rollbacks=%u stalls=%u",
                        confirmed, net.avg_ping, net.jitter, rb.total_count, rb.total_stalls);
        const auto idle = gekko_peer_receive_idle_ms(g, 1 - seat);
        sampled_idle_ms = idle;
        const bool waiting = health.waiting(now, idle);
        if (waiting != warned) {
            DREAM_LOG_INFO(Netplay, "Peer wait=%d idle_ms=%u confirmed=%d", waiting, idle,
                           confirmed);
            warned = waiting;
        }
        auto title = timing.sample(now, net, rb, idle, params.delay[seat], active_ra);
        if (pair.window)
            m.sink()->set_timing(waiting ? "Waiting for peer | " + title : title);
    };
    auto pump = [&] {
        if (m.sink())
            m.sink()->pump();
        gekko_network_poll(g);
        publish_timing();
    };
    auto notices = [&] {
        int count = 0;
        const auto list = gekko_session_events(g, &count);
        for (int i = 0; i < count; ++i) {
            const auto& notice = *list[i];
            if (notice.type == GekkoSessionStarted) {
                started = true;
                DREAM_LOG_INFO(Netplay, "Gekko session ready");
            }
            if (notice.type == GekkoTimeSync && pair.realtime && !loads.loading()) {
                require(notice.data.time_sync.frame == driver.frame(), "stale time sync");
                pacing.Publish(notice.data.time_sync.extra_us);
            }
            require(notice.type != GekkoPlayerDisconnected, "Gekko peer disconnected");
            require(notice.type != GekkoDesyncDetected, "Gekko desync detected");
        }
    };
    auto poll = [&] {
        if (room)
            room->poll();
        if (m.sink())
            m.sink()->pump();
        int count = 0;
        // Give queued input a poll before restoring expiry after the grace period.
        auto events = gekko_update_session_held(g, &count);
        const unsigned current = health.timeout(Clock::now());
        if (timeout != current) {
            timeout = current;
            gekko_set_disconnect_timeout(g, timeout);
        }
        if (quality.waiting)
            observe(false);
        if (trace)
            trace->process(driver, events, count);
        else
            driver.process(events, count);
        notices();
        publish_timing();
        const auto frontier = gekko_confirmed_frame(g);
        if (frontier > confirmed) {
            progress = Clock::now();
            if (confirmed < 0)
                gekko_set_input_prediction_window(g, History::depth);
            driver.confirm(frontier);
            while (confirmed < frontier) {
                auto& step = at(++confirmed);
                require(step.frame == confirmed, "lost unconfirmed step");
                inputs = input_digest(inputs, step.keys);
                sum.ta = sum.ta * 16777619ull ^ step.output.ta;
                sum.pcm = sum.pcm * 16777619ull ^ step.output.pcm;
                if (Room::check_due(confirmed)) {
                    require(pending_frame == confirmed, "missing confirmed checkpoint");
                    if (room)
                        room->check_confirmed(confirmed, pending_state, inputs, sum);
                    else
                        report_check(confirmed, pending_state, inputs, sum);
                }
                if (m.sink())
                    m.sink()->confirm(confirmed);
            }
        }
    };
    int drain_to = -1;
    auto gate = [&] {
        if (!room)
            return -1;
        for (int i = std::max(consumed + 1, driver.frame() - History::depth); i <= driver.frame();
             ++i) {
            if (loads.accepts(at(i).output.load))
                return i;
        }
        return -1;
    };
    const auto began = Clock::now();
    auto log_summary = [&](const char* status, double elapsed, const GekkoRollbackStats& stats) {
        DREAM_LOG_INFO(Netplay,
                       "Session %s seat=%u confirmed=%d checks=%u barriers=%u lockstep=%u "
                       "rollbacks=%u depth=%u stalls=%u elapsed_s=%.3f",
                       status, pair.seat, confirmed + 1, room ? room->checks_passed() : 0u,
                       barriers, locked, stats.total_count, stats.max_frames, stats.total_stalls,
                       elapsed);
        quality.close(Clock::now());
        DREAM_LOG_INFO(
            Netplay,
            "Input waits=%u wait_ms=%llu longest_ms=%llu unacked_peak=%u sample_gap_ms=%llu",
            quality.waits, quality.total_ms, quality.longest_ms, quality.unacked,
            quality.sample_gap_ms);
        driver.log_replays();
    };
    try {
        while (confirmed < last || gate() >= 0) {
            poll();
            require(Clock::now() - progress <
                        std::chrono::seconds(loads.loading() || drain_to >= 0 ? 30 : 15),
                    "input confirmation timeout");
            const auto trigger = gate();
            if (trigger >= 0 && drain_to < 0) {
                // Unconfirmed input can still erase this trigger. A held
                // poll replays corrections without sampling a new input.
                if (confirmed < trigger) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
                quality.close(Clock::now());
                quality.sampled = false;
                set_ra(0);
                poll();
                // The remote may be waiting in a control exchange for up to 30s.
                // No synthetic ACKs and no extension of the control deadline.
                health.boundary(true, Clock::now());
                timeout = 0;
                gekko_set_disconnect_timeout(g, timeout);
                drain_to = room->align_load(trigger, at(trigger).output.load, driver.frame(), pump);
                require(drain_to <= last, "load extends beyond session");
                progress = Clock::now();
            }
            if (drain_to >= 0 && confirmed != driver.frame()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            if (drain_to >= 0 && driver.frame() < drain_to)
                gekko_set_input_prediction_window(g, 0);
            if (drain_to >= 0 && confirmed == drain_to) {
                require(trigger >= 0, "confirmed trigger vanished");
                driver.boundary(*g);
                if (trace)
                    trace->boundary(driver.frame());
                if (loads.loading() && pair.wait_ms) {
                    const auto until = Clock::now() + std::chrono::milliseconds(pair.wait_ms);
                    while (Clock::now() < until) {
                        room->poll();
                        pump();
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                }
                if (m.sink())
                    m.sink()->publish(false);
                room->barrier(loads.loading() ? 2u : 1u, confirmed, m.state_hash(), inputs, sum, pump);
                ++barriers;
                consumed = trigger;
                drain_to = -1;
                loads.confirm(at(trigger).output.load);
                driver.lockstep(loads.loading());
                gekko_set_input_prediction_window(g, loads.predicts_inputs() ? History::depth : 0);
                set_ra(loads.loading() ? 0 : ra);
                pacing.Reset();
                progress = deadline = Clock::now();
                health.boundary(loads.loading(), progress);
                quality.sampled = false;
                continue;
            }
            const int next = driver.frame() + 1;
            if (started && next <= last && (!pair.realtime || Clock::now() >= deadline)) {
                if (sampled != next) {
                    if (!loads.loading() && drain_to < 0)
                        quality.sample(Clock::now());
                    auto key = sample(source, m, first + next, seat, pulse, m.sink());
                    gekko_add_local_input(g, seat, &key);
                    sampled = next;
                }
                int count = 0;
                const auto previews = driver.previews();
                const bool synchronized = loads.loading() || drain_to >= 0;
                const auto period = std::chrono::nanoseconds(m.system().spg.frame_cycles() * 5);
                const bool catching_up = Clock::now() >= deadline + period;
                auto batch = gekko_update_session_ready(g, &count, !synchronized);
                if (trace)
                    trace->process(driver, batch, count);
                else
                    driver.process(batch, count);
                notices();
                observe(!synchronized && driver.frame() != next);
                if (driver.frame() == next) {
                    if (synchronized) {
                        require(driver.previews() == previews && gekko_confirmed_frame(g) == next,
                                "prediction during load");
                        if (loads.loading())
                            ++locked;
                    }
                    if (pair.realtime) {
                        // Guest clocks never change. Bound catch-up after a stall to one VBlank.
                        const auto extra = pacing.Tick(!synchronized && !catching_up);
                        if (extra > 0)
                            ++slowdowns;
                        deadline = std::max(
                            deadline + period +
                                std::chrono::nanoseconds(static_cast<long long>(extra * 1000)),
                            Clock::now());
                    }
                    continue;
                }
                if (pair.realtime && Clock::now() >= deadline + period) {
                    pacing.Tick(false);
                    deadline = Clock::now();
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    } catch (...) {
        // Snapshot before abandon() tries to restore the last confirmed step.
        // Never replace a guest failure with a secondary cleanup error.
        bool leaving = false;
        try {
            throw;
        } catch (const std::exception& error) {
            const std::string_view why = error.what();
            leaving = player_left(why);
            if (trace)
                trace->failure(m, why);
        } catch (...) {
        }
        if (!leaving) {
            GekkoNetworkStats net{};
            gekko_network_stats(g, 1 - seat, &net);
            DREAM_LOG_ERROR(
                Netplay,
                "First failure phase=%s seat=%u frame=%d attempted=%d confirmed=%d depth=%d "
                "RA=%u loading=%d pc=0x%08x vblank=%llu RTT=%.1f J=%.1f last_sample_idle_ms=%u",
                driver.phase(), pair.seat, driver.frame(), driver.attempted(), confirmed,
                driver.rewind_depth(), static_cast<unsigned>(active_ra), loads.loading(),
                m.system().ctx.pc, static_cast<unsigned long long>(m.system().spg.frames()),
                net.avg_ping, net.jitter, sampled_idle_ms);
        }
        GekkoRollbackStats stats{};
        gekko_rollback_stats(g, &stats);
        log_summary("interrupted", std::chrono::duration<double>(Clock::now() - began).count(),
                    stats);
        // A link failure must not leave a speculative machine for a future caller.
        // Preserve the original error if the VM itself stopped during advance.
        try {
            const auto from = driver.frame();
            driver.abandon();
            DREAM_LOG_DEBUG(Rollback, "Abandoned frame=%d restored=%d confirmed=%d", from,
                            driver.frame(), confirmed);
            std::fprintf(stderr, "abandoned frame=%d restored=%d confirmed=%d\n", from,
                         driver.frame(), confirmed);
        } catch (const std::exception& error) {
            DREAM_LOG_ERROR(Rollback, "Discarding stopped machine confirmed=%d", confirmed);
            std::fprintf(stderr, "discarding stopped machine: %s\n", error.what());
        }
        throw;
    }
    set_ra(0);
    poll();
    driver.boundary(*g);
    const auto elapsed = std::chrono::duration<double>(Clock::now() - began).count();
    const auto state = m.state_hash();
    if (m.sink())
        m.sink()->publish(false);
    if (room)
        room->barrier(3, last, state, inputs, sum, pump);
    const auto& net = pair.network;
    const auto until =
        Clock::now() + std::chrono::milliseconds(100 + 2 * (net.lag_ms + net.jitter_ms));
    while (Clock::now() < until) {
        if (room) {
            room->finish_poll();
            gekko_network_poll(g);
        } else
            poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    GekkoRollbackStats stats{};
    gekko_rollback_stats(g, &stats);
    log_summary("complete", elapsed, stats);
    if (trace)
        trace->finish(m, state);
    const auto traffic = link.counts();
    std::printf(
        "PASS seat=%u confirmed=%d rollbacks=%u depth=%u inputs=%016llx TA=%016llx PCM=%016llx "
        "state=%016llx barriers=%u lockstep=%u previews=%u paced=%u elapsed_s=%.3f reused=%u "
        "packets=%llu net_lost=%llu burst_lost=%llu net_seed=%u checks=%u\n",
        pair.seat, confirmed + 1, stats.total_count, stats.max_frames, inputs, sum.ta, sum.pcm,
        state, barriers, locked, driver.previews(), slowdowns, elapsed, driver.reused(),
        traffic.packets, traffic.lost, traffic.burst, net.seed, room ? room->checks_passed() : 0u);
}

constexpr unsigned window_steps = 1000000;
constexpr Parameters defaults{{2, 2}, 1};

// Both entry points negotiate and cold boot the same guest on the simulation thread.
auto match_runner(const Boot& boot, const std::function<UploadProbe(System&)>& make_probe,
                  unsigned steps, bool pulse, std::string record = {}) {
    return [boot, make_probe, steps, pulse, record](SessionProfile& profile, Room& room,
                                                    const RoomOptions& options, Parameters agreed,
                                                    OutputSink* sink) {
        Boot start = boot;
        start.sink = sink;
        room.negotiate(start, agreed, steps);
        Machine guest(profile);
        MatchTrace trace(start, agreed, options.seat, record);
        try {
            // Inactive polls drain the peer's retries without acknowledging
            // its boot barrier before we have our own state to compare.
            guest.start(start, {}, [&room] { room.poll(); });
        } catch (const std::exception& e) {
            if (player_left(e.what()))
                throw;
            trace.failure(guest, e.what());
            DREAM_LOG_ERROR(Netplay,
                            "First failure phase=boot seat=%u first=%u pc=0x%08x vblank=%llu",
                            options.seat, start.first, guest.system().ctx.pc,
                            static_cast<unsigned long long>(guest.system().spg.frames()));
            throw;
        }
        try {
            const auto initial = guest.state_hash();
            trace.booted(initial);
            room.barrier(0, -1, initial, 0, {}, [&] {
                if (sink)
                    sink->pump();
            });
            auto probe = make_probe ? make_probe(guest.system()) : UploadProbe{};
            play_pair(guest, probe, start.first, steps, options, agreed, pulse, &room, &trace);
        } catch (const std::exception& e) {
            trace.failure(guest, e.what());
            throw;
        }
        return 0;
    };
}

void validate_rules(const Adapter& adapter) {
    require(adapter.rules.empty() == (adapter.set_rules == nullptr),
            "register room rules and their cold-boot callback together");
}
}  // namespace

Adapter bind_adapter(const boot::GameProfile& game, Adapter adapter) {
    validate_rules(adapter);
    if (adapter.compatibility == Compatibility{}) {
#ifdef AW_NETPLAY_PAYLOAD_CRC32
        constexpr auto crc = AW_NETPLAY_PAYLOAD_CRC32;
#else
        constexpr std::uint32_t crc = 0;  // Framework-only build without a cartridge.
#endif
        adapter.compatibility = linked_compatibility(game, 1, 1, crc, adapter.enabled_patches);
    }
    return adapter;
}

#ifdef DREAM_WITH_RENDERER
boot::LobbyExit open_lobby(boot::Live& live, const std::string& config, boot::StartMatch& match,
                           const std::function<UploadProbe(System&)>& probe, Adapter adapter) {
    Boot start;
    start.config = config;
    start.first = adapter.first_step;
    require(start.first >= Adapter::earliest_step, "first VBlank must be positive");
    validate_rules(adapter);
    start.adapter = adapter;
    RoomOptions options(adapter.rules);
    options.window = options.realtime = true;
    return visit_lobby(live, match, start, options, defaults,
                       match_runner(start, probe, window_steps, false));
}
#endif

static int run_driver(int argc, char** argv, const boot::GameProfile& game,
                      const std::function<UploadProbe(System&)>& make_probe, Adapter adapter) try {
    Boot boot;
    Parameters params;
    unsigned steps = 12;
    bool check = false, pulse = false;
    std::string record, replay;
    RoomOptions pair(adapter.rules);
    bool first_set = false, steps_set = false, loopback = false;
    bool explicit_rules = false, menu = false, explicit_config = false;
#ifdef DREAM_WITH_RENDERER
    menu = argc == 1;
#endif
    bool set_delay[2]{}, set_ra = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view key(argv[i]);
        if (key == "--lobby") {
            menu = true;
            continue;
        }
        if (key == "--fixed-clock") {
            pair.fixed_clock = true;
            continue;
        }
        if (key == "--ready") {
            pair.ready = true;
            continue;
        }
        if (key == "--audio") {
            pair.audio = true;
            continue;
        }
        if (key == "--window") {
            pair.window = true;
            continue;
        }
        if (key == "--realtime") {
            pair.realtime = true;
            continue;
        }
        if (key == "--pulse") {
            pulse = true;
            continue;
        }
        if (key == "--verify") {
            check = true;
            continue;
        }
        if (key == "--help") {
            std::puts(
                "--config game/game.toml --replay-input FILE --start VBLANK --steps N "
                "--d1 0..8 --d2 0..8 --ra 0..3 --pulse --verify "
                "--loopback 1|2 --port BASE\n"
                "Outbound Gekko simulation (LAN and loopback): --lag-ms 0..250 "
                "--jitter-ms 0..250 --loss-pct 0..100 --net-seed 0..1000000\n"
                "--burst-every N --burst-count K (drop K packets starting at N, 2N, ...; K < N)\n"
                "--lobby (default in window build with no arguments)\n"
                "--record-netplay NEW_FILE (host or join) | --replay-netplay FILE (offline)\n"
                "--host PEER_IP | --join PEER_IP --ready "
                "[--fixed-clock] [--realtime] [--window | --audio] [--volume 0..100] "
                "[--load-wait-ms 0..10000]");
            for (const auto& rule : adapter.rules)
                std::printf("--%s %d..%d (host only, default %d)\n", rule.key, rule.option.first,
                            rule.option.last, rule.option.default_value);
            return 0;
        }
        require(++i < argc, "missing option value");
        if (key == "--config") {
            boot.config = argv[i];
            explicit_config = true;
        } else if (key == "--record-netplay")
            record = argv[i];
        else if (key == "--replay-netplay")
            replay = argv[i];
        else if (key == "--replay-input")
            boot.replay = argv[i];
        else if (key == "--host" || key == "--join") {
            require(pair.peer.empty() && !loopback, "select a single LAN role");
            pair.seat = key == "--host" ? 1u : 2u;
            pair.peer = argv[i];
            require(!pair.peer.empty(), "missing peer IPv4");
        } else if (key == "--nvram")
            throw std::invalid_argument("--nvram is no longer supported in netplay");
        else if (key == "--volume")
            pair.volume = number(argv[i]);
        else if (key == "--load-wait-ms")
            pair.wait_ms = number(argv[i]);
        else if (key == "--start") {
            first_set = true;
            boot.first = number(argv[i]);
        } else if (key == "--steps") {
            steps_set = true;
            steps = number(argv[i]);
        } else if (key == "--loopback") {
            require(pair.peer.empty(), "select loopback or LAN");
            loopback = true;
            pair.seat = number(argv[i]);
        } else if (key == "--lag-ms")
            pair.network.lag_ms = number(argv[i]);
        else if (key == "--jitter-ms")
            pair.network.jitter_ms = number(argv[i]);
        else if (key == "--loss-pct")
            pair.network.loss_pct = number(argv[i]);
        else if (key == "--net-seed")
            pair.network.seed = number(argv[i]);
        else if (key == "--burst-every")
            pair.network.burst_every = number(argv[i]);
        else if (key == "--burst-count")
            pair.network.burst_count = number(argv[i]);
        else if (key == "--port")
            pair.port = number(argv[i]);
        else if (key == "--d1") {
            set_delay[0] = true;
            params.delay[0] = number(argv[i]);
        } else if (key == "--d2") {
            set_delay[1] = true;
            params.delay[1] = number(argv[i]);
        } else if (key == "--ra") {
            set_ra = true;
            params.runahead = number(argv[i]);
        } else {
            const auto it =
                std::find_if(adapter.rules.begin(), adapter.rules.end(), [&](const RoomRule& rule) {
                    return key.starts_with("--") && key.substr(2) == rule.key;
                });
            require(it != adapter.rules.end(), "unknown option");
            const auto value = number(argv[i]);
            require(it->option.accepts(value), "invalid room rule value");
            pair.rules[it - adapter.rules.begin()] = value;
            explicit_rules = true;
        }
    }
    if (!first_set)
        boot.first = menu || !pair.peer.empty() ? adapter.first_step : adapter.local_start();
    require(steps && boot.first >= Adapter::earliest_step, "VBlanks and step counts start at one");
    require(pair.seat <= 2 && !(pair.seat && check), "select loopback or local verification");
    require(pair.network.valid(), "invalid network simulation settings");
    const auto ra = params.effective_ra();
    require(record.empty() || (!pair.peer.empty() && !std::filesystem::exists(record)),
            "record-netplay requires a new file and a direct IP session");
    require(replay.empty() || (!menu && !pair.seat && !check && !explicit_rules && !pair.ready &&
                               !pair.window && !pair.audio && boot.replay.empty() && !pulse),
            "netplay replay runs offline");
    if (menu || !replay.empty()) {
        require(!pair.seat && !loopback && !check && !pair.ready && !pulse && boot.replay.empty() &&
                    !explicit_rules,
                "lobby uses interactive roles and rules, live input and a temporary board");
        pair.window = menu;
        if (!explicit_config && !std::filesystem::is_regular_file(boot.config)) {
            // A developer build can be run from Explorer. A standalone copy
            // uses the same local first-run setup as the offline application.
            boot.config = host::development_profile(
                host::launcher ? host::launcher->root : std::filesystem::absolute(argv[0]).parent_path()).string();
        }
    }
    adapter = bind_adapter(game, adapter);
    if (menu || !pair.peer.empty()) {
        require(!explicit_rules || pair.seat == 1, "only the host sets game rules");
        for (unsigned i = 0; i < 2; ++i)
            if (!set_delay[i])
                params.delay[i] = defaults.delay[i];
        if (!set_ra)
            params.runahead = defaults.runahead;
        if (!steps_set)
            steps = pair.window ? window_steps : 1800;
        pair.realtime |= pair.window || pair.audio;
        boot.adapter = adapter;
    }
    auto match = match_runner(boot, make_probe, steps, pulse, record);
    if (menu) {
#ifdef DREAM_WITH_RENDERER
        return run_lobby(argv[0], game, boot, pair, params, match);
#else
        throw std::invalid_argument("--lobby requires a renderer build");
#endif
    }
    SessionProfile profile(argv[0], game, boot.config, adapter);
    if (profile.cancelled)
        return 0;
    if (!replay.empty()) {
        boot.adapter = adapter;
        return MatchTrace::replay(replay, boot, profile, make_probe);
    }
    if (!pair.peer.empty()) {
        auto run = [&](OutputSink* sink) {
            Room room(pair);
            return match(profile, room, pair, params, sink);
        };
        if (pair.window || pair.audio) {
#ifdef DREAM_WITH_RENDERER
            return run_window(profile, pair.window, pair.volume,
                              [&](OutputSink& sink) { return run(&sink); });
#else
            throw std::invalid_argument("--audio and --window require a renderer build");
#endif
        }
        return run(nullptr);
    }
    require(!pair.audio && !pair.window && !pair.ready && !explicit_rules && !pair.wait_ms,
            "LAN options require --host or --join");
    Machine machine(profile);
    machine.start(boot);
    auto probe = make_probe ? make_probe(machine.system()) : UploadProbe{};
    if (pair.seat) {
        play_pair(machine, probe, boot.first, steps, pair, params, pulse, nullptr);
        return 0;
    }
    Session session;
    require(gekko_create(&session.raw, GekkoGameSession), "Gekko creation failed");
    auto config = session_config();
    gekko_start(session.raw, &config);
    for (int i = 0; i < 2; ++i) {
        require(gekko_add_actor(session.raw, GekkoLocalPlayer, nullptr) == i,
                "actor creation failed");
        gekko_set_local_delay(session.raw, i, static_cast<unsigned char>(params.delay[i]));
    }
    gekko_set_runahead(session.raw, static_cast<unsigned char>(ra));
    std::vector<Step> group;
    Output sum;
    std::uint64_t inputs = 0;
    Driver driver(machine, probe, [&](const Step& step) {
        group.push_back(step);
        inputs = input_digest(inputs, step.keys);
        sum.ta = sum.ta * 16777619ull ^ step.output.ta;
        sum.pcm = sum.pcm * 16777619ull ^ step.output.pcm;
        sum.draws += step.output.draws;
        sum.samples += step.output.samples;
    });
    std::size_t peak = 0, refs = 0;
    double replay_ms = 0, elapsed = 0;
    unsigned groups = 0;
    LocalInput sources[2];
    Checkpoint::Image before;
    for (unsigned i = 0; i < steps; ++i) {
        if (check && group.empty())
            before = machine.capture(full);
        const auto t = Clock::now();
        int count = 0;
        auto events = gekko_update_session_held(session.raw, &count);
        driver.process(events, count);
        for (int seat = 0; seat < 2; ++seat) {
            auto key = sample(sources[seat], machine, boot.first + i, seat, pulse);
            gekko_add_local_input(session.raw, seat, &key);
        }
        events = gekko_update_session_ready(session.raw, &count, true);
        driver.process(events, count);
        require(driver.frame() == static_cast<int>(i), "unexpected Gekko stall");
        driver.confirm(gekko_confirmed_frame(session.raw));
        if (check && Room::check_due(driver.frame()))
            report_check(driver.frame(), driver.history().fingerprint(), inputs, sum);
        elapsed += std::chrono::duration<double, std::milli>(Clock::now() - t).count();
        peak = std::max(peak, driver.history().retained_bytes());
        refs = std::max(refs, driver.history().references());
        if (group.size() == History::depth || i + 1 == steps) {
            if (check) {
                replay_ms += check_group(machine, probe, before, group);
                ++groups;
            }
            group.clear();
        }
    }
    require(driver.previews() == ra * steps, "unexpected runahead count");
    std::printf(
        "PASS first=%u steps=%u D=%u/%u RA=%u previews=%u groups=%u "
        "inputs=%016llx draws=%u TA=%016llx samples=%u PCM=%016llx state=%016llx "
        "retained_bytes=%zu refs=%zu "
        "step_ms=%.3f undo_and_untracked_replay_ms=%.3f\n",
        boot.first, steps, params.delay[0], params.delay[1], ra, driver.previews(), groups, inputs,
        sum.draws, sum.ta, sum.samples, sum.pcm, machine.state_hash(), peak, refs, elapsed / steps,
        groups ? replay_ms / groups : 0.0);
    return 0;
} catch (const std::exception& error) {
    DREAM_LOG_ERROR(Netplay, "Netplay driver stopped with an error");
    std::fprintf(stderr, "netplay: %s\n", error.what());
    return 1;
}

int headless(int argc, char** argv, const boot::GameProfile& game,
             const std::function<UploadProbe(System&)>& make_probe, Adapter adapter) {
    log::Session logging;
    return run_driver(argc, argv, game, make_probe, std::move(adapter));
}

}  // namespace dream::netplay
