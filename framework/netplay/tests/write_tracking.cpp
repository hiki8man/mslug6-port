#include <ostream>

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

TEST_CASE("RAM fast stores preserve both ends of a rollback bitmap word boundary") {
    mem::DcMemory m;
    History h(m);
    h.reset(-1, empty_devices());
    constexpr auto edge = 64u * mem::WriteWatch::block;
    constexpr auto first = 0x8c000000u + edge - 4;
    constexpr auto alias = 0xac000000u + edge;
    constexpr auto original = UINT64_C(0x0123456789abcdef);
    m.write64(first, original);
    for (unsigned saved = 0; saved != 4; ++saved) {
        h.begin();
        if (saved & 1)
            m.write16(first, 0);
        if (saved & 2)
            m.write8(alias, 0);
        m.write64(first, UINT64_MAX);
        m.write32(alias, 1);
        CHECK(m.read64(first) == UINT64_C(0x00000001ffffffff));
        h.discard();
        CHECK(m.read64(first) == original);
    }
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

TEST_CASE("runahead restores only touched VRAM pages after preview draws consumed them") {
    mem::DcMemory m;
    constexpr auto page = mem::DcMemory::kVramPage;
    constexpr auto boundary = 0x04000000u + 64 * page;
    Checkpoint devices({}, 0, Checkpoint::Scope::Devices);
    m.capture(devices);
    History h(m);
    h.reset(-1, devices.image());
    h.begin();
    m.write32(boundary - 2, 0x12345678);
    const auto first = m.take_vram_pages();
    CHECK(first.count() == 2);
    CHECK(first[63]);
    CHECK(first[64]);
    // The 32-bit view maps byte offset 4096 onto physical page 2.
    m.write8(0x05000000u + page, 1);
    const auto second = m.take_vram_pages();
    CHECK(second.count() == 1);
    CHECK(second[2]);
    Checkpoint undo(h.discard(), 0, Checkpoint::Scope::Devices);
    m.capture(undo);
    undo.restore();
    CHECK(m.take_vram_pages() == (first | second));
    CHECK(m.read32(boundary - 2) == 0);
    CHECK(m.read8(0x05000000u + page) == 0);
    undo.restore();
    CHECK(m.take_vram_pages().none());
}

TEST_CASE("a rewind marks both referenced and raw VRAM pages and keeps pending writes") {
    mem::DcMemory m;
    constexpr auto base = 0x04000000u;
    constexpr auto page = mem::DcMemory::kVramPage;
    History h(m, [](unsigned dest) -> std::optional<Upload> {
        if (!dest)
            return Upload{512, 64};
        return std::nullopt;
    });
    h.reset(-1, empty_devices());
    h.begin();
    m.set_qacr(0, 4);
    m.write32(0xe0000000, 0xcafe);
    m.sq_flush(0xe0000000);
    const auto target = h.commit(empty_devices());
    h.begin();
    m.write32(base, 9);
    m.write32(0x8c000200, 0xcafe);
    h.commit(empty_devices());
    REQUIRE(h.references() == 1);
    h.begin();
    m.write8(base + mem::DcMemory::kVramSize - 1, 17);
    h.commit(empty_devices());
    CHECK(m.take_vram_pages().count() == 2);
    m.mark_vram_dirty_range(page, 2 * page);
    h.rewind(target);
    const auto dirty = m.take_vram_pages();
    CHECK(dirty.count() == 3);
    CHECK(dirty[0]);
    CHECK(dirty[1]);
    CHECK(dirty[dirty.size() - 1]);
    CHECK(m.read32(base) == 0xcafe);
    CHECK(m.read8(base + mem::DcMemory::kVramSize - 1) == 0);
    h.rewind(target);
    CHECK(m.take_vram_pages().none());
}

TEST_CASE("a full restore invalidates audio and VRAM independently of device rewind") {
    mem::DcMemory m;
    History h(m);
    h.reset(-1, empty_devices());
    Checkpoint full;
    m.capture(full);
    h.begin();
    m.write8(0x00800010, 19);
    m.write8(0x04000010, 20);
    CHECK(m.take_vram_pages().count() == 1);
    CHECK(m.take_audio_pages().all());
    h.commit(empty_devices());
    Checkpoint load(full.image());
    m.capture(load);
    load.restore();
    h.begin();
    CHECK(m.take_audio_pages().all());
    CHECK(m.take_vram_pages().all());
    CHECK(m.read8(0x00800010) == 0);
    CHECK(m.read8(0x04000010) == 0);
    h.discard();
}
}  // namespace
}  // namespace dream::netplay
