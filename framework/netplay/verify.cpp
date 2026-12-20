#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

#include "dream/runtime/system.h"

#include "boot/boot.h"
#include "netplay/driver.h"
#include "netplay/headless.h"
#include "netplay/input.h"
#include "netplay/loopback.h"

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
void require(bool valid, const char* reason) {
    if (!valid)
        throw std::runtime_error(reason);
}
void compare(const Checkpoint::Image& a, const Checkpoint::Image& b, int frame) {
    if (*a == *b)
        return;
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
struct PairOptions {
    unsigned seat = 0, port = 39061, lag = 0;
};

// Test both wires even without a private input recording.
std::uint32_t sample(LocalInput& source, Machine& m, unsigned vf, int seat, bool pulse) {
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

std::uint64_t digest(Machine& m) {
    const auto image = m.capture(full);
    std::uint64_t value = 14695981039346656037ull;
    for (auto b : *image) value = (value ^ b) * 1099511628211ull;
    return value;
}

void pair_test(Machine& m, const UploadProbe& probe, unsigned first, unsigned steps,
               const PairOptions& pair, const Parameters& params, bool pulse) {
    const int seat = static_cast<int>(pair.seat) - 1;
    Loopback link(pair.port, seat, pair.lag);
    Session session;
    require(gekko_create(&session.raw, GekkoGameSession), "Gekko creation failed");
    auto* g = session.raw;
    auto config = session_config();
    gekko_start(g, &config);
    gekko_net_adapter_set(g, &link.adapter);
    for (int i = 0; i < 2; ++i) {
        const int handle = i == seat ? gekko_add_actor(g, GekkoLocalPlayer, nullptr)
                                     : gekko_add_actor(g, GekkoRemotePlayer, &link.address);
        require(handle == i, "invalid Gekko seat");
    }
    gekko_set_local_delay(g, seat, static_cast<unsigned char>(params.delay[seat]));
    gekko_set_runahead(g, static_cast<unsigned char>(params.effective_ra()));
    // There is no pre-frame-zero save event in GameSession.
    gekko_set_input_prediction_window(g, 0);
    std::vector<Step> timeline(steps);
    Driver driver(m, probe, [&](const Step& step) { timeline.at(step.frame) = step; });
    LocalInput source;
    bool started = false;
    int sampled = -1, confirmed = -1;
    const int last = static_cast<int>(steps) - 1;
    auto progress = Clock::now();
    auto poll = [&] {
        int count = 0;
        auto batch = gekko_update_session_held(g, &count);
        driver.process(batch, count);
        const auto notices = gekko_session_events(g, &count);
        for (int i = 0; i < count; ++i) {
            const auto code = notices[i]->type;
            if (code == GekkoSessionStarted)
                started = true;
            require(code != GekkoPlayerDisconnected && code != GekkoDesyncDetected,
                    "Gekko peer lost or desynchronized");
        }
        const auto frontier = gekko_confirmed_frame(g);
        if (frontier > confirmed) {
            progress = Clock::now();
            if (confirmed < 0)
                gekko_set_input_prediction_window(g, History::depth);
            driver.confirm(frontier);
            confirmed = frontier;
        }
    };
    while (confirmed < last) {
        poll();
        require(Clock::now() - progress < std::chrono::seconds(15), "loopback sync timed out");
        const int next = driver.frame() + 1;
        if (started && next <= last) {
            if (sampled != next) {
                auto key = sample(source, m, first + next, seat, pulse);
                gekko_add_local_input(g, seat, &key);
                sampled = next;
            }
            int count = 0;
            auto batch = gekko_update_session_ready(g, &count, true);
            driver.process(batch, count);
            if (driver.frame() == next)
                continue;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto until = Clock::now() + std::chrono::milliseconds(100 + 2 * pair.lag);
    while (Clock::now() < until) {
        poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    gekko_set_runahead(g, 0);
    driver.boundary(*g);
    GekkoRollbackStats stats{};
    gekko_rollback_stats(g, &stats);
    Output sum;
    std::uint64_t inputs = 0;
    for (const auto& step : timeline) {
        inputs = input_digest(inputs, step.keys);
        sum.ta = sum.ta * 16777619ull ^ step.output.ta;
        sum.pcm = sum.pcm * 16777619ull ^ step.output.pcm;
    }
    std::printf(
        "PASS seat=%u confirmed=%d rollbacks=%u depth=%u inputs=%016llx TA=%016llx PCM=%016llx "
        "state=%016llx\n",
        pair.seat, confirmed + 1, stats.total_count, stats.max_frames, inputs, sum.ta, sum.pcm,
        digest(m));
}
}  // namespace

int headless(int argc, char** argv, const boot::GameProfile& game,
             const std::function<UploadProbe(System&)>& make_probe) try {
    Boot boot;
    Parameters params;
    unsigned steps = 12;
    bool check = false, pulse = false;
    PairOptions pair;
    for (int i = 1; i < argc; ++i) {
        const std::string_view key(argv[i]);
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
                "--loopback 1|2 --port BASE --lag-ms 0..250");
            return 0;
        }
        require(++i < argc, "missing option value");
        if (key == "--config")
            boot.config = argv[i];
        else if (key == "--replay-input")
            boot.replay = argv[i];
        else if (key == "--start")
            boot.first = number(argv[i]);
        else if (key == "--steps")
            steps = number(argv[i]);
        else if (key == "--loopback")
            pair.seat = number(argv[i]);
        else if (key == "--lag-ms")
            pair.lag = number(argv[i]);
        else if (key == "--port")
            pair.port = number(argv[i]);
        else if (key == "--d1")
            params.delay[0] = number(argv[i]);
        else if (key == "--d2")
            params.delay[1] = number(argv[i]);
        else if (key == "--ra")
            params.runahead = number(argv[i]);
        else
            throw std::invalid_argument("unknown option");
    }
    require(steps && boot.first, "VBlanks and step counts start at one");
    require(pair.seat <= 2 && !(pair.seat && check), "select loopback or local verification");
    const auto ra = params.effective_ra();
    Machine machine(game);
    machine.start(argv[0], boot);
    auto probe = make_probe(machine.system());
    if (pair.seat) {
        pair_test(machine, probe, boot.first, steps, pair, params, pulse);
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
        sum.draws, sum.ta, sum.samples, sum.pcm, digest(machine), peak, refs, elapsed / steps,
        groups ? replay_ms / groups : 0.0);
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "netplay: %s\n", error.what());
    return 1;
}

}  // namespace dream::netplay
