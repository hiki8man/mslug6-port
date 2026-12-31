#include "netplay/transport/udp_worker.h"
#include "netplay/lobby.h"

#include <array>
#include <chrono>
#include <future>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "dream/runtime/pvr/spg.h"
#include "dream/runtime/sdk.h"
#include "dream/runtime/sh4/translation_plan.h"
#include "dream/translator/config/game_config.h"

#include "doctest.h"
#include "netplay/peer_health.h"
#include "rom/rom_setup.h"
#include "session/game_profile.h"
#include <gekko_time_sync.h>

namespace dream::netplay {
namespace {

using namespace std::chrono_literals;

TEST_CASE("connection expiry is independent of a confirmed resource wait") {
    PeerHealth h;
    auto t = PeerHealth::Time{};
    CHECK(h.timeout(t) == 15000u);
    CHECK_FALSE(h.waiting(t, 2999));
    CHECK(h.waiting(t, 3000));
    h.boundary(true, t);
    CHECK(h.timeout(t + 20s) == 0);
    h.boundary(false, t + 20s);
    CHECK_FALSE(h.waiting(t + 24999ms, 20000));
    CHECK(h.timeout(t + 25s) == 15000u);
}

TEST_CASE("failed forward attempts open one prediction wait until the first good poll") {
    InputQuality q;
    auto t = PeerHealth::Time{};
    q.observe(t, {8, true}, false);
    CHECK(q.waits == 0);
    q.observe(t + 1ms, {7, true}, true);
    q.observe(t + 2ms, {8, true}, true);
    q.observe(t + 6ms, {1, false}, false);
    q.observe(t + 8ms, {1, false}, true);
    CHECK(q.waits == 1);
    CHECK(q.longest_ms == 5);
    CHECK(q.total_ms == 5);
    CHECK(q.unacked == 8);
    Gekko::TimeSyncClock pace;
    pace.Reset();
    for (int i = 0; i < 29; ++i) {
        pace.Publish(100);
        CHECK(pace.Tick(true) == 0);
    }
    pace.Publish(100);
    CHECK(pace.Tick(false) == 0);
    CHECK(pace.Tick(true) == 0);
    pace.Publish(200);
    CHECK(pace.Tick(true) == 200);
}

TEST_CASE("bounded UDP queues preserve old datagrams and wrap in order") {
    DatagramRing<4> q;
    for (int batch = 0; batch < 200; ++batch) {
        for (int i = 0; i < 4; ++i) {
            REQUIRE(q.next());
            q.next()->size = i;
            q.publish();
        }
        CHECK_FALSE(q.next());
        for (int i = 0; i < 4; ++i) {
            REQUIRE(q.front());
            CHECK(q.front()->size == i);
            q.pop();
        }
        CHECK_FALSE(q.front());
    }
    CHECK(q.peak() == 4);
}

TEST_CASE("UDP queue drops and peaks follow the local phase at receipt") {
    DatagramRing<2> ring;
    ReceiveStats stats;
    auto receive = [&] {
        auto* slot = ring.next();
        stats.current().record(slot ? ring.publish() : ring.capacity, !slot);
    };
    receive();
    receive();
    receive();
    stats.phase = ReceiveStats::Sync;
    ring.pop();
    receive();
    stats.phase = ReceiveStats::Play;
    ++stats.current().input_dropped;
    stats.phase = ReceiveStats::Load;
    receive();
    ring.pop();
    ring.pop();
    stats.phase = ReceiveStats::Play;
    receive();
    CHECK(stats.by_phase[ReceiveStats::Boot].packets == 3);
    CHECK(stats.by_phase[ReceiveStats::Boot].peak == 2);
    CHECK(stats.by_phase[ReceiveStats::Boot].dropped == 1);
    CHECK(stats.by_phase[ReceiveStats::Sync].peak == 2);
    CHECK(stats.by_phase[ReceiveStats::Sync].dropped == 0);
    CHECK(stats.by_phase[ReceiveStats::Play].dropped == 0);
    CHECK(stats.by_phase[ReceiveStats::Play].peak == 1);
    CHECK(stats.by_phase[ReceiveStats::Play].input_dropped == 1);
    CHECK(stats.by_phase[ReceiveStats::Load].dropped == 1);
    CHECK(stats.by_phase[ReceiveStats::Load].peak == 2);
    CHECK(stats.by_phase[ReceiveStats::Finish].packets == 0);
}

constexpr Compatibility test_id{2, 1, 1, 1, 0x12345678, Compatibility{}.mode | 1u, 456, 789};

constexpr RoomRule test_rules[]{
    {"rounds", "test.rounds", MenuOption::number(2, 10, 1, 4)},
    {"extra", "test.extra", MenuOption::toggle(true)},
};

TEST_CASE("the first synchronized input has a preceding VBlankOut on a fresh board") {
    sched::Scheduler scheduler;
    sh4::Intc cpu;
    holly::Intc controller(cpu);
    pvr::Spg spg(scheduler, controller);
    std::vector<std::uint64_t> latches;
    spg.on_vblank_out = [&] { latches.push_back(spg.frames()); };
    scheduler.advance(2 * spg.frame_cycles());
    REQUIRE(latches.size() == 2);
    Adapter adapter;
    CHECK(latches[0] + 1 == adapter.first_step);
    CHECK(latches[1] == adapter.first_step);
    CHECK(Boot{}.first == adapter.first_step);
    adapter.first_step = 37;
    CHECK(adapter.local_start() == 37);
    adapter.verification_step = 81;
    CHECK(adapter.local_start() == 81);
    CHECK(adapter.first_step == 37);
}

TEST_CASE("unregistered P2P values stay empty and registered values are bounded") {
    Adapter plain;
    RoomOptions empty(plain.rules);
    CHECK(plain.rules.empty());
    CHECK_FALSE(plain.crop_enabled);
    CHECK(empty.accepts({0, 0}));
    CHECK_FALSE(empty.accepts({1, 0}));
    CHECK_FALSE(empty.accepts({0, 1}));
    RoomOptions one(RuleList(test_rules).first(1));
    CHECK(one.rules[0] == 4);
    CHECK(one.accepts({2, 0}));
    CHECK_FALSE(one.accepts({2, 1}));
    CHECK_FALSE(one.accepts({1, 0}));
    RoomOptions two(test_rules);
    CHECK(two.accepts({10, 1}));
    CHECK_FALSE(two.accepts({11, 0}));
    CHECK_FALSE(two.accepts({3, 2}));
    const RoomRule duplicate[] = {test_rules[1], test_rules[1]};
    CHECK_THROWS_AS(RoomOptions{duplicate}, std::runtime_error);
    const RoomRule overflow[] = {test_rules[0], test_rules[1], test_rules[0]};
    CHECK_THROWS_AS(RoomOptions{overflow}, std::runtime_error);
}

TEST_CASE("compatibility ignores paths and formatting but preserves game and patch identity") {
    rom::ChipSpec chips[] = {{{"chip", 0, 4096}, 1234}};
    rom::Cartridge cart{chips, 1, 8, 256, "game.bin"};
    boot::GameProfile game{};
    game.id = "example";
    game.cartridge = &cart;
    game.embedded_config = "[game]\nid='example'\ntitle='Test'\nregion='JP'\n"
                           "[binary]\npath='test.bin'\nload_address=0x8C010000\nentry=0x8C010000\n"
                           "[atomiswave]\ncart='local/cart'\n";
    static constexpr std::string_view patches[] = {"a", "bc"};
    auto identify = [&] { return linked_compatibility(game, 1, 1, 42, patches); };
    const auto id = identify();
    {
        using native::sdk::Module;
        // The lobby may run on top of a paused local --no-native session.
        native::sdk::Session local(false, nullptr);
        CHECK(identify() == id);
        std::array<std::uint64_t, native::sdk::module_count> seen{};
        for (std::size_t i = 0; i < seen.size(); ++i) {
            auto module = static_cast<Module>(i);
            const auto prior = native::sdk::configured(module);
            native::sdk::set_enabled(module, !prior);
            const auto peer = identify();
            native::sdk::set_enabled(module, prior);
            CHECK_THROWS(require_compatible(id, peer));
            CHECK_THROWS(require_compatible(peer, id));
            CHECK_NOTHROW(require_compatible(peer, peer));
            CHECK(identify() == id);
            for (std::size_t j = 0; j < i; ++j)
                CHECK(seen[j] != peer.patches);
            seen[i] = peer.patches;
        }
        // Static builds must keep the old default and helpers-only identities.
        if (!(id.mode & 2u) && native::sdk::module_overrides() == 0) {
            CHECK(id.patches == 0xa49db729a8992b5aull);
            CHECK(seen[static_cast<unsigned>(Module::Helpers)] == 0xda86d084b9adc5afull);
        }
        const bool audio = native::sdk::configured(Module::Audio);
        const bool system = native::sdk::configured(Module::System);
        native::sdk::set_enabled(Module::Audio, !audio);
        native::sdk::set_enabled(Module::System, !system);
        const auto both = identify();
        native::sdk::set_enabled(Module::Audio, audio);
        native::sdk::set_enabled(Module::System, system);
        native::sdk::set_enabled(Module::System, !system);
        native::sdk::set_enabled(Module::Audio, !audio);
        CHECK(identify() == both);
        CHECK_THROWS(require_compatible(both, id));
        native::sdk::set_enabled(Module::System, system);
        native::sdk::set_enabled(Module::Audio, audio);
    }
    CHECK(id.math_version() == sh4::fp::kMathVersion);
    CHECK(id.timing_version() == sh4::kTimingVersion);
    CHECK(id.cartridge == 0xd2facf4a16707a9dull);  // Original layout fingerprint.
    chips[0].mapped_size = 2048;
    CHECK(identify().cartridge != id.cartridge);
    chips[0].mapped_size = 0;
    cart.region_size = 8192;
    const auto padded = identify();
    CHECK(padded.cartridge != id.cartridge);
    cart.fill = 0xFF;
    CHECK(identify().cartridge != padded.cartridge);
    cart.fill = 0;
    cart.region_size = 0;
    game.embedded_config = "# second installation\n[game]\nid = 'example'\ntitle='Title'\n"
                           "region = 'JP'\n[binary]\npath='other.bin'\nentry=0x8c010000\n"
                           "load_address=0x8c010000\n[atomiswave]\ncart='data/cart'\n";
    CHECK(identify() == id);
    constexpr std::string_view other[] = {"ab", "c"};
    CHECK(linked_compatibility(game, 1, 1, 42, other).patches != id.patches);
    ++chips[0].expected_crc;
    CHECK(identify().cartridge != id.cartridge);
    --chips[0].expected_crc;
    game.embedded_config = "[game]\nid='example'\ntitle='Test'\nregion='US'\n"
                           "[binary]\npath='test.bin'\nload_address=0x8C010000\nentry=0x8C010000\n"
                           "[atomiswave]\ncart='local/cart'\n";
    CHECK(identify().cartridge != id.cartridge);
}

TEST_CASE("netplay pins the linked dispatch plan until the last session leaves") {
    const auto before = sh4::translation_plan();
    constexpr auto pc = 0x8cffff00u;
    {
        sh4::TranslationPin session;
        {
            auto nested = session;
            sh4::set_interpret_range(pc, pc + 4);
        }
        sh4::set_interpret_functions({{pc, pc + 4}});
        const sh4::FunctionEntry entry{pc, nullptr, nullptr, 0, pc + 4};
        const sh4::ResumeRoute route{pc + 2, pc};
        sh4::register_functions(&entry, 1);
        sh4::register_resume_routes(&route, 1);
        const auto pinned = sh4::translation_plan();
        CHECK(pinned.hidden_lo == before.hidden_lo);
        CHECK(pinned.hidden_hi == before.hidden_hi);
        CHECK(pinned.hidden.empty());
        CHECK(pinned.entries.size() == before.entries.size());
        CHECK_FALSE(pinned.routes.contains(pc + 2));
    }
    sh4::set_interpret_range(pc, pc + 4);
    CHECK(sh4::translation_plan().hidden_lo == (pc & 0x1fffffffu));
    sh4::set_interpret_range(0, 0);
}

TEST_CASE("fallback netplay compares semantic discovery rules and dispatch overrides") {
    rom::ChipSpec chips[] = {{{"chip", 0, 4096}, 1234}};
    rom::Cartridge cart{chips, 1, 8, 256, "game.bin"};
    boot::GameProfile game{};
    game.id = "example";
    game.cartridge = &cart;
    const std::string config = "[game]\nid='example'\ntitle='Test'\nregion='JP'\n"
                               "[binary]\npath='test.bin'\nload_address=0x8C010000\n"
                               "entry=0x8C010000\n[atomiswave]\ncart='local/cart'\n[functions]\n";
    auto identify = [&](const std::string& rules) {
        const auto text = config + rules;
        auto profile = game;
        profile.embedded_config = text.c_str();
        return linked_compatibility(profile, 1, 1, 42, {});
    };
    const auto id = identify("");
#if defined(DREAM_RUNTIME_INTERPRETER) || defined(DREAM_DEV_INTERPRETER)
    CHECK((id.mode & 2u) != 0);
    const auto seeded = identify("extra=[0x8c010008, 0x8c010010]");
    CHECK(seeded == identify("extra=[0x8c010010, 0x8c010008, 0x8c010008]"));
    CHECK_THROWS_WITH(require_compatible(id, seeded), "netplay translation plan or patches mismatch");
    CHECK(id != identify("exclude=[0x8c010008]"));
    CHECK(id != identify("sweep=false"));
    CHECK(id != identify("[hooks]\n'0x8c010008'='foo'"));
    CHECK(id != identify("[[relocations]]\nsource=0x8c010000\nsize=8\ndest=0x8c020000"));
    sh4::set_interpret_functions({{0x8c010008, 0x8c01000c}});
    const auto masked = identify("");
    sh4::set_interpret_functions({});
    CHECK(masked != id);
    CHECK(identify("") == id);
    translator::GameConfig local;
    std::string error;
    game.embedded_config = config.c_str();
    REQUIRE(translator::parse_game_config(config + "pointers=false", {}, local, error));
    CHECK_THROWS_WITH(verify_session_data(game, local, id, {}),
                      "netplay translation plan or patches mismatch");
#else
    CHECK((id.mode & 2u) == 0);
    if (!native::sdk::module_overrides())
        CHECK(id.patches == 14695981039346656037ull);  // Original empty patch fingerprint.
#endif
}

TEST_CASE("netplay checks every compatibility field independently") {
    CHECK_NOTHROW(require_compatible(test_id, test_id));
    CHECK_THROWS_WITH(require_compatible({}, {}), "game revision or cartridge mismatch");
    auto reject = [](auto field, const char* reason) {
        auto peer = test_id;
        ++(peer.*field);
        CHECK_THROWS_WITH(require_compatible(test_id, peer), reason);
    };
    reject(&Compatibility::protocol, "netplay protocol mismatch");
    reject(&Compatibility::core, "simulation core or mode mismatch");
    reject(&Compatibility::mode, "simulation core or mode mismatch");
    reject(&Compatibility::game, "game revision or cartridge mismatch");
    reject(&Compatibility::program_crc, "game revision or cartridge mismatch");
    reject(&Compatibility::cartridge, "game revision or cartridge mismatch");
    reject(&Compatibility::rules, "netplay rules or patches mismatch");
    reject(&Compatibility::patches, "netplay rules or patches mismatch");
}

TEST_CASE("SH-4 revisions share the wire mode word without changing execution flags") {
    CHECK(test_id.mode == 0x00010101u);  // Math v1, timing v1, window checkpoint mode.
    auto legacy = test_id;
    legacy.mode = 1;
    CHECK_THROWS_WITH(require_compatible(test_id, legacy), "SH-4 math version mismatch");
    CHECK_THROWS_WITH(require_compatible(legacy, legacy), "SH-4 math version mismatch");
    auto newer = test_id;
    newer.mode += 1u << 16;
    CHECK_THROWS_WITH(require_compatible(test_id, newer), "SH-4 math version mismatch");
    auto old_timing = test_id;
    old_timing.mode &= ~0xff00u;
    CHECK(old_timing.mode == 0x00010001u);
    CHECK_THROWS_WITH(require_compatible(test_id, old_timing), "SH-4 timing version mismatch");
    CHECK_THROWS_WITH(require_compatible(old_timing, old_timing), "SH-4 timing version mismatch");
    newer = test_id;
    newer.mode += 1u << 8;
    CHECK_THROWS_WITH(require_compatible(test_id, newer), "SH-4 timing version mismatch");
}

TEST_CASE("an unversioned or mismatched external core cannot negotiate as its host") {
    struct Reset {
        ~Reset() { set_external_core_version(sh4::kExecutionVersion); }
    } reset;
    for (auto version :
         {0u, sh4::kExecutionVersion + (1u << 16), sh4::kExecutionVersion + (1u << 8)}) {
        set_external_core_version(version);
        CHECK_THROWS_WITH(require_compatible(test_id, test_id),
                          "local core.aot SH-4 execution version mismatch");
    }
    set_external_core_version(sh4::kExecutionVersion);
    CHECK_NOTHROW(require_compatible(test_id, test_id));
}

template <typename Poll>
bool until(Poll poll) {
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    do {
        if (poll())
            return true;
        std::this_thread::sleep_for(1ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

TEST_CASE("LAN host falls back from a busy port and releases its match socket on exit") {
    RoomOptions one;
    CHECK(one.port == 10086);
    one.seat = 1;
    Lobby occupied(one, {}, test_id);
    // The default port may already be in use outside this test.
    one.port = occupied.state().port;
    REQUIRE(one.port != 0);
    {
        Lobby host(one, {}, test_id);
        REQUIRE(host.state().port != 0);
        REQUIRE(host.state().port != one.port);
        auto two = one;
        two.seat = 2;
        two.peer = "127.0.0.1";
        two.port = host.state().port;
        Lobby guest(two, {}, test_id);
        REQUIRE(until([&] {
            occupied.poll();
            host.poll(12);
            guest.poll(12);
            return host.state().connected && guest.state().connected;
        }));
        CHECK_FALSE(occupied.state().connected);
        CHECK(guest.state().port == two.port);
        host.ready(true);
        guest.ready(true);
        std::unique_ptr<Room> a, b;
        REQUIRE(until([&] {
            if (!a)
                a = host.poll();
            if (!b)
                b = guest.poll();
            return a && b;
        }));
        CHECK(a->session() == b->session());
        b.reset();
        CHECK_THROWS_WITH(until([&] {
                              a->poll();
                              return false;
                          }),
                          "peer left");
        one.port = two.port;
    }
    Lobby reopened(one, {}, test_id);
    CHECK(reopened.state().port == one.port);
    CHECK_FALSE(reopened.state().connected);
}

TEST_CASE("P2P lobby reviews host settings before promoting its socket") {
    RoomOptions one(test_rules);
    one.seat = 1;
    one.port = 20000 + std::random_device{}() % 18000;
    auto two = one;
    two.seat = 2;
    two.peer = "127.0.0.1";
    Parameters d1{{3, 0}, 3}, d2{{0, 0}, 0};
    Lobby host(one, d1, test_id);
    two.port = host.state().port;
    host.ready(true);
    CHECK_FALSE(host.state().local_ready);
    CHECK_FALSE(host.state().rtt_ms.has_value());
    auto guest = std::make_unique<Lobby>(two, d2, test_id);
    CHECK_FALSE(guest->state().rtt_ms.has_value());
    auto review = [&] {
        REQUIRE_FALSE(host.poll());
        REQUIRE_FALSE(guest->poll());
    };
    REQUIRE(until([&] {
        review();
        return host.state().connected && guest->state().connected;
    }));
    for (const auto* s : {&host.state(), &guest->state()}) {
        CHECK(s->delay == 3);
        CHECK(s->ra == 3);
        CHECK(s->rules[0] == 4);
        CHECK(s->rules[1]);
    }

    SUBCASE("exit before ready leaves the remote lobby") {
        guest.reset();
        CHECK_THROWS_WITH(until([&] { return !!host.poll(); }), "peer left");
    }

    SUBCASE("both peers measure RTT, expire old samples and resume without changing readiness") {
        guest->ready(true);
        auto measured = [&] {
            review();
            return host.state().peer_ready && host.state().rtt_ms && guest->state().rtt_ms;
        };
        REQUIRE(until(measured));
        // Neither side can echo a new probe while the two pollers are idle.
        // Any response queued before the stall must be too old to count.
        std::this_thread::sleep_for(1600ms);
        review();
        CHECK_FALSE(host.state().rtt_ms.has_value());
        CHECK_FALSE(guest->state().rtt_ms.has_value());
        CHECK(host.state().peer_ready);
        CHECK(guest->state().local_ready);
        // A full round trip needs at least one more turn of these two
        // sequential pollers, even on a zero-latency loopback link.
        REQUIRE(until([&] {
            std::this_thread::sleep_for(20ms);
            return measured();
        }));
        CHECK(*host.state().rtt_ms >= 15u);
        CHECK(*guest->state().rtt_ms >= 15u);
        CHECK_FALSE(host.state().local_ready);
        CHECK_FALSE(guest->state().peer_ready);
    }

    SUBCASE("only the host edits rules and every rule change cancels guest readiness") {
        guest->set_rules({6, false}, 0, 0);
        CHECK(guest->state().rules[0] == 4);
        CHECK(guest->state().rules[1]);
        CHECK(guest->state().delay == 3);
        CHECK(guest->state().ra == 3);
        CHECK_THROWS_WITH(host.set_rules({1, 0}, 2, 1), "invalid P2P settings");
        CHECK_THROWS_WITH(host.set_rules({5, 2}, 2, 1), "invalid P2P settings");
        CHECK_THROWS_WITH(host.set_rules({4, true}, 9, 0), "invalid P2P settings");
        CHECK_THROWS_WITH(host.set_rules({4, true}, 8, 4), "invalid P2P settings");
        auto change = [&](unsigned level, bool extra, unsigned delay, unsigned ra) {
            guest->ready(true);
            REQUIRE(until([&] {
                review();
                return host.state().peer_ready;
            }));
            const auto& s = host.state();
            host.set_rules(s.rules, s.delay, s.ra);
            CHECK(s.peer_ready);
            host.set_rules({level, extra}, delay, ra);
            CHECK_FALSE(s.peer_ready);
            REQUIRE(until([&] {
                review();
                return !guest->state().local_ready;
            }));
            for (const auto* player : {&s, &guest->state()}) {
                CHECK(player->rules[0] == level);
                CHECK(player->rules[1] == extra);
                CHECK(player->delay == delay);
                CHECK(player->ra == (ra > delay ? delay : ra));
            }
        };
        change(4, true, 8, 3);
        change(4, true, 8, 2);
        change(5, true, 8, 2);
        change(5, false, 8, 2);
        change(5, false, 0, 2);
    }

    SUBCASE("ready needs the exact revision and cancellation supersedes an in-flight start") {
        guest->ready(true);
        REQUIRE(until([&] {
            review();
            return host.state().peer_ready;
        }));
        host.set_rules({4, true}, 5, 3);
        host.set_rules({4, true}, 3, 3);
        CHECK_FALSE(host.state().peer_ready);
        REQUIRE(until([&] {
            review();
            return !guest->state().local_ready;
        }));

        host.set_rules({7, false}, 5, 2);
        host.ready(true);
        host.set_rules({8, true}, 1, 1);
        REQUIRE(until([&] {
            review();
            return guest->state().peer_ready;
        }));
        CHECK(guest->state().rules[0] == 7);
        CHECK_FALSE(guest->state().rules[1]);
        CHECK(guest->state().delay == 5);
        CHECK(guest->state().ra == 2);

        // Deliver the guest's Ready to the host, then cancel before processing
        // the host's reply. The old in-flight Start must not launch the guest.
        guest->ready(true);
        REQUIRE_FALSE(guest->poll());
        REQUIRE(until([&] {
            REQUIRE_FALSE(host.poll());
            return host.state().peer_ready;
        }));
        guest->ready(false);
        REQUIRE(until([&] {
            review();
            return !host.state().peer_ready;
        }));

        guest->ready(true);
        std::unique_ptr<Room> a, b;
        REQUIRE(until([&] {
            if (!a)
                a = host.poll();
            if (!b)
                b = guest->poll();
            return a && b;
        }));
        REQUIRE(a->session() == b->session());
        Boot first, second;
        first.adapter.compatibility = second.adapter.compatibility = test_id;
        first.config.clear();
        second.config.clear();
        // Both callers still have their original, different defaults. The
        // negotiated values must come from the last review on both peers.
        auto join = std::async(std::launch::async, [&] { b->negotiate(second, d2, 60); });
        a->negotiate(first, d1, 60);
        join.get();
        CHECK(first.rules[0] == 7);
        CHECK(second.rules[0] == 7);
        CHECK_FALSE(first.rules[1]);
        CHECK_FALSE(second.rules[1]);
        CHECK(first.rtc == second.rtc);
        for (const auto* timing : {&d1, &d2}) {
            CHECK(timing->delay[0] == 5);
            CHECK(timing->delay[1] == 5);
            CHECK(timing->runahead == 2);
            CHECK(timing->effective_ra() == 2);
        }

        // A control exchange must preserve input that arrived on the same socket.
        constexpr std::array<char, 4> input{'a', '\0', 'b', 'c'};
        REQUIRE(a->send_input(input));
        auto sync = std::async(std::launch::async, [&] { b->barrier(0, -1, 42, 0, {}, {}); });
        // Drain repeated boot messages while the local guest is still running.
        // The fast peer must keep retrying until we can compare both states.
        for (int i = 0; i < 3; ++i) {
            CHECK(sync.wait_for(20ms) == std::future_status::timeout);
            a->poll();
        }
        a->barrier(0, -1, 42, 0, {}, {});
        sync.get();
        std::array<char, 4> received{};
        REQUIRE(until([&] {
            b->poll();
            return b->take_input(received) == input.size();
        }));
        CHECK(received == input);
        CHECK(b->take_input(received) == 0);

        REQUIRE(b->send_input(input));
        received.fill(0);
        REQUIRE(until([&] {
            a->poll();
            return a->take_input(received) == input.size();
        }));
        CHECK(received == input);
        CHECK(a->take_input(received) == 0);
        b.reset();
        CHECK_THROWS_WITH(until([&] {
                              a->poll();
                              return false;
                          }),
                          "peer left");
    }
}

TEST_CASE("LAN lobby rejects incompatible rules or pacing and reuses the port") {
    RoomOptions one;
    one.seat = 1;
    one.port = 20000 + std::random_device{}() % 18000;
    auto two = one;
    two.seat = 2;
    two.peer = "127.0.0.1";
    Lobby host(one, {}, test_id);
    two.port = host.state().port;
    {
        auto legacy = test_id;
        legacy.mode &= 0xffffu;
        Lobby mismatch(two, {}, legacy);
        CHECK_THROWS_WITH(until([&] {
                              host.poll();
                              return !!mismatch.poll();
                          }),
                          "SH-4 math version mismatch");
        CHECK_FALSE(host.state().connected);
    }
    {
        auto legacy = test_id;
        legacy.mode &= ~0xff00u;
        Lobby mismatch(two, {}, legacy);
        CHECK_THROWS_WITH(until([&] {
                              host.poll();
                              return !!mismatch.poll();
                          }),
                          "SH-4 timing version mismatch");
        CHECK_FALSE(host.state().connected);
    }
    {
        auto stale = test_id;
        ++stale.rules;
        Lobby mismatch(two, {}, stale);
        CHECK_THROWS_WITH(until([&] {
                              host.poll();
                              return !!mismatch.poll();
                          }),
                          "netplay rules or patches mismatch");
        CHECK_FALSE(host.state().connected);
    }
    two.realtime = true;
    {
        Lobby mismatch(two, {}, test_id);
        CHECK_THROWS_WITH(until([&] {
                              host.poll();
                              return !!mismatch.poll();
                          }),
                          "build or session mismatch");
        CHECK_FALSE(host.state().connected);
    }
    two.realtime = false;
    Lobby guest(two, {}, test_id);
    REQUIRE(until([&] {
        host.poll();
        guest.poll();
        return host.state().connected && guest.state().connected;
    }));
    CHECK_FALSE(host.state().peer_ready);
    CHECK_FALSE(guest.state().local_ready);
}

TEST_CASE("direct LAN rematches use a new session and validate before applying host rules") {
    RoomOptions one(test_rules);
    one.seat = 1;
    one.port = 20000 + std::random_device{}() % 18000;
    one.peer = "127.0.0.1";
    one.ready = true;
    one.fixed_clock = true;
    auto two = one;
    two.seat = 2;
    two.rules[0] = 8;
    two.rules[1] = false;
    std::uint64_t previous = 0;
    constexpr const char* failures[] = {"game revision or cartridge mismatch",
                                        "build or session mismatch", "SH-4 math version mismatch",
                                        "SH-4 timing version mismatch"};
    for (unsigned attempt = 0; attempt <= std::size(failures); ++attempt) {
        Room host(one), guest(two);
        Boot first, second;
        first.adapter.compatibility = second.adapter.compatibility = test_id;
        if (attempt == 0)
            ++second.adapter.compatibility.program_crc;
        if (attempt == 2)
            second.adapter.compatibility.mode += 1u << 16;
        if (attempt == 3)
            second.adapter.compatibility.mode += 1u << 8;
        first.config.clear();
        second.config.clear();
        second.rtc = 123;
        Parameters d1{{4, 0}, 3}, d2{{0, 2}, 1};
        auto join = std::async(std::launch::async,
                               [&] { guest.negotiate(second, d2, attempt == 1 ? 61 : 60); });
        if (attempt < std::size(failures)) {
            const char* reason = failures[attempt];
            CHECK_THROWS_WITH(host.negotiate(first, d1, 60), reason);
            CHECK_THROWS_WITH(join.get(), reason);
            CHECK(second.rtc == 123);
            CHECK(second.rules[0] == 0);
        } else {
            host.negotiate(first, d1, 60);
            join.get();
            CHECK(second.rtc == first.rtc);
            CHECK(second.rules[0] == one.rules[0]);
            CHECK(second.rules[1] == one.rules[1]);
            for (const auto* timing : {&d1, &d2}) {
                CHECK(timing->delay[0] == 4);
                CHECK(timing->delay[1] == 2);
                CHECK(timing->runahead == 1);
            }
        }
        CHECK(host.session() == guest.session());
        CHECK(host.session() != previous);
        previous = host.session();
    }
}

TEST_CASE("network simulation repeats by seat and packet index and separates burst loss") {
    NetworkConditions config;
    config.lag_ms = 17;
    PacketSimulator clean(config, 0);
    CHECK(clean.next_delay_ms().value() == 17);
    config.jitter_ms = 20;
    config.loss_pct = 7;
    config.burst_every = 50;
    config.burst_count = 3;
    config.seed = 97;
    PacketSimulator a(config, 0), b(config, 0), other(config, 1);
    config.jitter_ms = 0;
    PacketSimulator flat(config, 0);
    bool independent = false, changed = false;
    for (unsigned i = 1; i <= 1000; ++i) {
        const auto delay = a.next_delay_ms();
        CHECK(delay == b.next_delay_ms());
        CHECK(delay.has_value() == flat.next_delay_ms().has_value());
        if (i >= 50 && i % 50 < 3)
            CHECK_FALSE(delay.has_value());
        independent |= delay != other.next_delay_ms();
        if (delay) {
            CHECK(*delay <= 37);
            changed |= *delay != 17;
        }
    }
    CHECK(independent);
    CHECK(changed);
    CHECK(a.counts().packets == 1000);
    CHECK(a.counts().burst == 58);
    CHECK(a.counts().lost > 0);
    config.burst_count = 50;
    CHECK_FALSE(config.valid());
    config.burst_count = 0;
    CHECK_FALSE(config.valid());
    config.burst_every = 0;
    config.loss_pct = 101;
    CHECK_FALSE(config.valid());
    config.loss_pct = 0;
    config.jitter_ms = 251;
    CHECK_FALSE(config.valid());
}

TEST_CASE("LAN compares only matching confirmed intervals across delayed and duplicate packets") {
    RoomOptions one;
    one.seat = 1;
    one.port = 20000 + std::random_device{}() % 18000;
    one.peer = "127.0.0.1";
    one.ready = true;
    auto two = one;
    two.seat = 2;
    Room host(one), guest(two);
    Boot first, second;
    first.adapter.compatibility = second.adapter.compatibility = test_id;
    Parameters a{}, b{};
    auto join = std::async(std::launch::async, [&] { guest.negotiate(second, b, 180); });
    host.negotiate(first, a, 180);
    join.get();
    CHECK_THROWS_WITH(host.check_confirmed(0, 1, 2, {}), "invalid confirmed checkpoint");
    host.check_confirmed(59, 1, 2, {3, 4});
    std::this_thread::sleep_for(110ms);
    host.poll();  // Retry while the first datagram is still queued.
    guest.poll();
    CHECK(guest.checks_passed() == 0);
    guest.check_confirmed(59, 1, 2, {3, 4});
    guest.check_confirmed(119, 5, 6, {7, 8});
    REQUIRE(until([&] {
        host.poll();
        guest.poll();
        return host.checks_passed() == 1 && guest.checks_passed() == 1;
    }));
    host.check_confirmed(119, 5, 6, {7, 8});
    REQUIRE(until([&] {
        host.poll();
        guest.poll();
        return host.checks_passed() == 2 && guest.checks_passed() == 2;
    }));
    host.check_confirmed(179, 123, 6, {7, 8});
    CHECK_THROWS_WITH(
        [&] {
            guest.check_confirmed(179, 124, 6, {7, 8});
            until([&] {
                guest.poll();
                return false;
            });
        }(),
        "confirmed frame mismatch");
}

}  // namespace
}  // namespace dream::netplay
