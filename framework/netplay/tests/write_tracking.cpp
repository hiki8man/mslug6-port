#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "netplay/history.h"

namespace dream::netplay {
namespace {
Checkpoint::Image empty_devices() {
    return std::make_shared<Checkpoint::Buffer>(1);
}

TEST_CASE("fast RAM flags cover aliases but never suppress the next block or step") {
    mem::DcMemory m, other;
    History h(m);
    const auto start = h.reset(-1, empty_devices());
    for (unsigned i = 1; i <= History::depth; ++i) {
        h.begin();
        m.write8(0x8c0000fc, 1);
        m.write32(0xac0000fc, 0xffffffff);
        // The first block is already marked. The second must still be captured.
        m.write64(0x0c0000fc, UINT64_MAX - i);
        m.write16(0x8c000100, static_cast<std::uint16_t>(i));
        other.write8(0x8c0000fc, 42);
        h.commit(empty_devices());
        h.begin();
        m.write64(0xac0000fc, 0);
        h.discard();
        CHECK(m.read16(0x8c000100) == i);
        CHECK(m.read32(0xac0000fc) == 0xffffffffu - i);
    }
    h.rewind(start);
    CHECK(m.read64(0x8c0000fc) == 0);
    CHECK(other.read8(0x8c0000fc) == 42);
}

TEST_CASE("wave snapshots include rewound pages and cancel unsampled previews") {
    mem::DcMemory m;
    constexpr auto base = 0x00800000u;
    constexpr auto page = mem::DcMemory::kAudioPage;
    History h(m);
    const auto initial = h.reset(-1, empty_devices());
    h.begin();
    CHECK(m.take_audio_pages().all());
    h.commit(empty_devices());
    h.begin();
    m.write32(base + page - 2, 0x12345678);
    auto bits = m.take_audio_pages();
    CHECK(bits.count() == 2);
    CHECK(bits[0]);
    CHECK(bits[1]);
    h.commit(empty_devices());
    h.begin();
    m.write8(base + page * 3, 1);
    h.discard();
    h.rewind(initial);
    h.begin();
    m.write8(base + page * 4, 1);
    bits = m.take_audio_pages();
    CHECK(bits.count() == 3);
    CHECK(bits[0]);
    CHECK(bits[1]);
    CHECK(bits[4]);
    CHECK(m.read32(base + page - 2) == 0);
    h.discard();
    h.begin();
    // Playback saw the discarded write. A later silent commit also needs refreshing.
    m.write8(base + page * 5, 2);
    h.commit(empty_devices());
    h.begin();
    bits = m.take_audio_pages();
    CHECK(bits.count() == 2);
    CHECK(bits[4]);
    CHECK(bits[5]);
    h.commit(empty_devices());
    h.begin();
    CHECK(m.take_audio_pages().none());
    h.discard();
    CHECK(m.take_audio_pages().all());
}

TEST_CASE("a full restore invalidates the audio view independently of device rewind") {
    mem::DcMemory m;
    History h(m);
    h.reset(-1, empty_devices());
    Checkpoint full;
    m.capture(full);
    h.begin();
    m.write8(0x00800010, 19);
    CHECK(m.take_audio_pages().all());
    h.commit(empty_devices());
    Checkpoint load(full.image());
    m.capture(load);
    load.restore();
    h.begin();
    CHECK(m.take_audio_pages().all());
    CHECK(m.read8(0x00800010) == 0);
    h.discard();
}
}  // namespace
}  // namespace dream::netplay
