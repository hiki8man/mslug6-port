#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>

#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "netplay/driver.h"
#include "netplay/input.h"
#include "netplay/timing.h"

namespace dream::netplay {
namespace {
Checkpoint::Image stamp(unsigned char value) {
    return std::make_shared<Checkpoint::Buffer>(32769, value);
}

TEST_CASE("each live seat cleans once, retries and recordings preserve the resolved buttons") {
    LocalInput p1, p2;
    constexpr unsigned left = maple::kLeft, right = maple::kRight;
    CHECK(p1.sample(0, false, [=] { return left; }) == left);
    CHECK(p2.sample(0, false, [=] { return right; }) == right);
    int reads = 0;
    auto both = [&] {
        ++reads;
        return left | right | coin;
    };
    CHECK(p1.sample(1, false, both) == (coin | right));
    CHECK(p1.sample(1, false, both) == (coin | right));
    CHECK(reads == 1);
    CHECK(p1.sample(2, false, both) == (coin | right));
    CHECK(p2.sample(1, false, both) == (coin | left));
    CHECK(p1.sample(3, false, [=] { return left; }) == left);
    CHECK(p2.sample(2, true, [=] { return right; }) == right);
    CHECK(p2.sample(3, false, both) == (coin | left));
    CHECK_THROWS_AS(p1.sample(1, false, both), std::logic_error);
}

TEST_CASE("first write only, RAM aliases, both VRAM views and sound RAM") {
    mem::DcMemory m;
    History h(m);
    const auto initial = h.reset(-1, stamp(0));
    h.begin();
    m.write64(0x8c0000fc, UINT64_MAX);
    m.write32(0xac0000fc, 0x12345678);
    m.write16(0x0c000100, 0x5555);
    m.write8(0x00800101, 42);
    m.write32(0xa4000100, 0x55);
    m.write32(0xa5000014, 0x66);
    m.set_qacr(0, 4);
    m.write32(0xe0000000, 0x77);
    m.sq_flush(0xe0000200);
    h.commit(stamp(1));
    CHECK(m.read32(0xa4000200) == 0x77);
    CHECK(m.read8(0x00800101) == 42);
    CHECK(*h.rewind(initial) == *stamp(0));
    CHECK(m.read64(0x8c0000fc) == 0);
    CHECK(m.read32(0xa4000100) == 0);
    CHECK(m.read32(0xa4000200) == 0);
    CHECK(m.read32(0xa5000014) == 0);
    CHECK(m.read8(0x00800101) == 0);
}

TEST_CASE("VRAM reference reads end-of-step RAM before undo, mismatches fall back to bytes") {
    mem::DcMemory m;
    History h(m, [](unsigned) { return Upload{512, 128}; });
    h.reset(-1, stamp(0));
    m.set_qacr(0, 4);
    h.begin();
    m.write32(0xe0000000, 0xcafe);
    m.sq_flush(0xe0000000);
    m.write32(0xa4000040, 0xfeed);
    const auto target = h.commit(stamp(1));
    h.begin();
    m.write32(0xa4000000, 7);
    m.write32(0xa4000040, 8);
    m.write32(0x8c000200, 0xcafe);
    m.write32(0x8c000240, 0xbad);
    h.commit(stamp(2));
    REQUIRE(h.references() == 1);
    h.begin();
    m.write32(0x8c000200, 9);
    h.commit(stamp(3));
    CHECK(*h.rewind(target) == *stamp(1));
    CHECK(m.read32(0x8c000200) == 0);
    CHECK(m.read32(0xa4000000) == 0xcafe);
    CHECK(m.read32(0xa4000040) == 0xfeed);
}

TEST_CASE("six-step history, previews, branch replacement and confirmed floor") {
    mem::DcMemory m;
    History h(m);
    const auto expired = h.reset(-1, stamp(9));
    Ticket ids[7]{};
    for (unsigned char i = 0; i < 7; ++i) {
        h.begin();
        m.write8(0x8c000000, i);
        ids[i] = h.commit(stamp(i));
    }
    h.begin();
    for (unsigned char i = 7; i < 10; ++i) m.write8(0x8c000000, i);
    CHECK(*h.discard() == *stamp(6));
    CHECK(h.current() == ids[6]);
    CHECK_THROWS_AS(h.rewind(expired), std::logic_error);
    CHECK(m.read8(0x8c000000) == 6);
    CHECK(*h.rewind(ids[0]) == *stamp(0));
    CHECK(m.read8(0x8c000000) == 0);
    h.begin();
    auto new_id = h.commit(stamp(10));
    CHECK_THROWS_AS(h.rewind(ids[1]), std::logic_error);
    h.trim();
    CHECK_THROWS_AS(h.rewind(ids[0]), std::logic_error);
    CHECK(*h.rewind(new_id) == *stamp(10));
}

TEST_CASE("disconnect keeps only the confirmed branch") {
    mem::DcMemory m;
    History h(m);
    h.reset(-1, stamp(0));
    for (unsigned char i = 1; i <= 7; ++i) {
        h.begin();
        m.write8(0x8c001000, i);
        h.commit(stamp(i));
    }
    CHECK_THROWS_AS(h.abandon_after(-1), std::logic_error);
    CHECK(*h.abandon_after(0) == *stamp(1));
    CHECK(h.current().frame == 0);
    CHECK(m.read8(0x8c001000) == 1);
    CHECK_THROWS_AS(h.abandon_after(1), std::logic_error);
}

TEST_CASE("automatic and serial fingerprints preserve the original peer checksum") {
    mem::DcMemory m;
    m.ram()[0] = 0x51;
    m.ram()[15] = 0xeb;
    m.ram()[mem::DcMemory::kRamSize - 1] = 0x81;
    m.vram()[16] = 0x7d;
    m.vram()[mem::DcMemory::kVramSize - 1] = 0x17;
    m.aram()[31] = 0xbc;
    m.aram()[mem::DcMemory::kAramSize - 1] = 0xc3;

    // Two distinct device pages, one full block and a 31-byte tail.
    auto devices = std::make_shared<Checkpoint::Buffer>(2 * 16384 + 63);
    for (std::size_t i = 0; i < devices->size(); ++i)
        (*devices)[i] = static_cast<std::uint8_t>(i + (i >> 8));

    // Pin the pre-parallel wire value independently of both implementations.
    constexpr std::uint64_t expected = 0xfcdbbd8df35c2ff5ull;
    History automatic(m);
    History serial(m, {}, FingerprintMode::Serial);
    automatic.reset(59, devices);
    serial.reset(59, devices);
    CHECK(serial.fingerprint() == expected);
    CHECK(automatic.fingerprint() == expected);
    // An untracked change with the same ticket must still be detected.
    m.ram()[15] ^= 0x80;
    CHECK(automatic.fingerprint() != expected);
    m.ram()[15] ^= 0x80;
    CHECK(automatic.fingerprint() == expected);
}

TEST_CASE("a state fingerprint covers the live banks and saved devices, independent of history") {
    mem::DcMemory m;
    History h(m);
    CHECK_THROWS_AS(h.fingerprint(), std::logic_error);
    const auto initial = h.reset(-1, stamp(0));
    const auto first = h.fingerprint();
    for (auto address : {0x8c000001u, 0xa4000020u, 0x00800101u}) {
        h.begin();
        m.write8(address, 42);
        CHECK_THROWS_AS(h.fingerprint(), std::logic_error);
        h.commit(stamp(0));
        CHECK(h.fingerprint() != first);
        h.rewind(initial);
        CHECK(h.fingerprint() == first);
    }
    h.begin();
    auto changed = std::make_shared<Checkpoint::Buffer>(*stamp(0));
    changed->back() = 1;
    h.commit(changed);
    CHECK(h.fingerprint() != first);
    h.rewind(initial);
    h.begin();
    m.write8(0x8c000000, 123);
    h.discard();
    h.reset(59, stamp(0));
    CHECK(h.fingerprint() == first);
}

Checkpoint::Image pads(const StepInfo& step) {
    auto data = std::make_shared<Checkpoint::Buffer>(32769, 0x5a);
    for (unsigned i = 0; i < 2; ++i) {
        const auto button = static_cast<std::uint16_t>(~step.keys[i]);
        std::memcpy(data->data() + step.buttons[i], &button, sizeof(button));
    }
    return data;
}

TEST_CASE("unread correction only replaces affected pad pages and reissues the child's ticket") {
    mem::DcMemory m;
    for (const std::size_t first : {128u, 16380u}) {
        History h(m);
        StepInfo step{
            {maple::kLeft, maple::kA}, {123, 456, 1, 735}, {true, true}, {first, first + 8}};
        const auto original = pads(step);
        const auto parent = h.reset(-1, original);
        h.begin();
        const auto old = h.commit(original, step);
        const auto retained = h.retained_bytes();
        h.begin();
        m.write32(0x8c000100, 1234);
        const auto abandoned = h.commit(original, step);
        step.keys = {maple::kRight, maple::kB};
        const auto result = h.reuse(parent, step.keys);
        REQUIRE(result.has_value());
        CHECK(result->output == step.output);
        CHECK(*result->devices == *pads(step));
        CHECK(m.read32(0x8c000100) == 0);
        CHECK(h.current().frame == old.frame);
        CHECK(h.current().serial != old.serial);
        History replay(m);
        replay.reset(old.frame, pads(step));
        CHECK(replay.fingerprint() == h.fingerprint());
        CHECK(h.retained_bytes() == retained + (first == 128 ? 16384 : 32768));
        CHECK_THROWS_AS(h.rewind(old), std::logic_error);
        CHECK_THROWS_AS(h.reuse(old, step.keys), std::logic_error);
        CHECK_THROWS_AS(h.rewind(abandoned), std::logic_error);
        // Another correction at the same origin must see the new button values.
        step.keys[0] = maple::kUp;
        const auto repeated = h.reuse(parent, step.keys);
        REQUIRE(repeated.has_value());
        CHECK(*repeated->devices == *pads(step));
        CHECK(*h.rewind(parent) == *original);
    }
}

TEST_CASE("only a confirmed load chooses prediction after its exit") {
    LoadGate gate;
    CHECK_FALSE(gate.loading());
    CHECK(gate.predicts_inputs());
    CHECK_FALSE(gate.accepts(Load::None));
    CHECK_FALSE(gate.accepts(Load::End));
    CHECK_THROWS_AS(gate.confirm(Load::End), std::logic_error);
    CHECK(gate.accepts(Load::BeginNoPrediction));
    CHECK(gate.predicts_inputs());

    gate.confirm(Load::BeginNoPrediction);
    CHECK(gate.loading());
    CHECK_FALSE(gate.predicts_inputs());
    CHECK_FALSE(gate.accepts(Load::Begin));
    CHECK(gate.accepts(Load::End));
    gate.confirm(Load::End);
    CHECK_FALSE(gate.loading());
    CHECK_FALSE(gate.predicts_inputs());

    gate.confirm(Load::Begin);
    CHECK(gate.loading());
    CHECK_FALSE(gate.predicts_inputs());
    gate.confirm(Load::End);
    CHECK_FALSE(gate.loading());
    CHECK(gate.predicts_inputs());
}

TEST_CASE("first-step reuse checks consumption per seat and rejects special keys or load fences") {
    mem::DcMemory m;
    History h(m);
    StepInfo step{{}, {}, {true, false}, {128, 136}};
    const auto original = pads(step);
    const auto parent = h.reset(-1, original);
    CHECK_FALSE(h.reuse(parent, {maple::kA, 0}).has_value());
    h.begin();
    const auto child = h.commit(original, step);
    CHECK_FALSE(h.reuse(parent, {}).has_value());
    CHECK_FALSE(h.reuse(parent, {0, maple::kC}).has_value());
    for (auto key : {coin, unsigned(maple::kD), 1u << 14, 1u << 15, 1u << 24,
                     unsigned(maple::kUp | maple::kDown), unsigned(maple::kLeft | maple::kRight)})
        CHECK_FALSE(h.reuse(parent, {key, 0}).has_value());
    for (auto gate : {Load::Begin, Load::BeginNoPrediction, Load::End}) {
        step.output.load = gate;
        h.begin();
        h.commit(original, step);
        CHECK_FALSE(h.reuse(parent, {maple::kA, 0}).has_value());
        CHECK_FALSE(h.reuse(child, {maple::kA, 0}).has_value());
        h.rewind(child);
    }
    CHECK(h.reuse(parent, {maple::kA, 0}).has_value());
}

TEST_CASE("unread corrections cover both panels, all six buttons and start") {
    mem::DcMemory m;
    for (unsigned seat : {0u, 1u}) {
        History h(m);
        StepInfo step{{}, {}, {true, true}, {128, 16384}};
        const auto neutral = pads(step);
        const auto parent = h.reset(-1, neutral);
        h.begin();
        h.commit(neutral, step);
        for (auto key : {maple::kUp, maple::kDown, maple::kLeft, maple::kRight, maple::kA,
                         maple::kB, maple::kC, maple::kX, maple::kY, maple::kZ, maple::kStart}) {
            step.keys[seat] = key;
            const auto press = h.reuse(parent, step.keys);
            REQUIRE(press.has_value());
            CHECK(*press->devices == *pads(step));
            step.keys[seat] = 0;
            const auto release = h.reuse(parent, step.keys);
            REQUIRE(release.has_value());
            CHECK(*release->devices == *neutral);
        }
        step.keys = {maple::kStart | maple::kRight | maple::kY,
                     maple::kLeft | maple::kX | maple::kZ};
        const auto combo = h.reuse(parent, step.keys);
        REQUIRE(combo.has_value());
        CHECK(*combo->devices == *pads(step));
        CHECK_FALSE(h.reuse(parent, {coin, maple::kStart}).has_value());
        CHECK(*h.rewind(parent) == *neutral);

        step.unread[seat] = false;
        h.begin();
        const auto child = h.commit(pads(step), step);
        for (auto key : {maple::kX, maple::kY, maple::kZ, maple::kStart}) {
            auto read = step.keys;
            read[seat] ^= key;
            CHECK_FALSE(h.reuse(parent, read).has_value());
        }
        CHECK(*h.rewind(child) == *pads(step));
    }
}

TEST_CASE("invalid or stale pad layout falls back without touching either seat") {
    mem::DcMemory m;
    History h(m);
    StepInfo step{{}, {}, {true, true}, {128, 136}};
    const auto original = pads(step);
    const auto parent = h.reset(-1, original);
    for (auto offset : {0u, 128u, 129u, 138u, 16383u, 32768u, 90000u}) {
        step.buttons[1] = offset;
        h.begin();
        const auto child = h.commit(original, step);
        CHECK_FALSE(h.reuse(parent, {maple::kA, maple::kB}).has_value());
        CHECK(h.current() == child);
        CHECK(*h.rewind(child) == *original);
        h.rewind(parent);
    }
}

TEST_CASE("LAN title tracks the latest correction and expires stale readings") {
    using namespace std::chrono_literals;
    TimingDisplay timing;
    const auto start = std::chrono::steady_clock::time_point{};
    GekkoNetworkStats net{};
    net.avg_ping = 23.6f;
    net.jitter = 2.4f;
    GekkoRollbackStats rb{};
    CHECK(timing.due(start));
    CHECK(timing.sample(start, net, rb, 0, 2, 1) == "24RTT-2J 2D 1RA 0RB");
    CHECK_FALSE(timing.due(start + 499ms));
    CHECK(timing.due(start + 500ms));
    rb.total_count = 1;
    rb.last_frames = 3;
    rb.max_frames = 6;
    CHECK(timing.sample(start + 500ms, net, rb, 0, 2, 1) == "24RTT-2J 2D 1RA 3RB");
    ++rb.total_count;
    CHECK(timing.sample(start + 1s, net, rb, 0, 2, 1) == "24RTT-2J 2D 1RA 3RB");
    CHECK(timing.sample(start + 2500ms, net, rb, 1500, 2, 0) == "?RTT-?J 2D 0RA 3RB");
    CHECK(timing.sample(start + 3s, net, rb, 0, 2, 1) == "24RTT-2J 2D 1RA 0RB");
}

TEST_CASE("runahead cannot exceed either player's input delay") {
    Parameters p{{4, 2}, 3};
    CHECK(p.effective_ra() == 2);
    p.delay[0] = 0;
    CHECK(p.effective_ra() == 0);
    p.delay[1] = 9;
    CHECK_THROWS_AS(p.effective_ra(), std::invalid_argument);
}
}  // namespace
}  // namespace dream::netplay
