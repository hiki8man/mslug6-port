#include <ostream>

#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "netplay/history.h"

namespace dream::netplay {
namespace {
Checkpoint::Image empty_devices() {
    return std::make_shared<Checkpoint::Buffer>(1);
}

TEST_CASE("a write batch observes replacement and removal of the current thread's watch") {
    struct Watch final : mem::WriteWatch {
        std::uint64_t bits = 0;
        Watch* next = nullptr;
        unsigned calls = 0;
        void capture(mem::Bank, unsigned) override {
            ++calls;
            active = next;
        }
    } first, second;
    std::uint8_t data[2 * mem::WriteWatch::block]{};
    constexpr auto bank = mem::Bank::Aram;
    for (auto* w : {&first, &second})
        w->ranges[static_cast<unsigned>(bank)] = {data, sizeof(data), &w->bits};
    first.next = &second;
    auto* prior = mem::WriteWatch::active;
    mem::WriteWatch::active = &first;
    mem::WriteWatch::Batch batch;
    batch.before(bank, data, 0, 2);
    batch.before(bank, data, 0, 2);
    batch.before(bank, data, mem::WriteWatch::block, 2);
    mem::WriteWatch::active = prior;
    CHECK(first.calls == 1);
    CHECK(second.calls == 1);
    CHECK(first.bits == 1);
    CHECK(second.bits == 1);
}

TEST_CASE("SQ RAM shares saved scalar blocks but captures the next block and the next step") {
    mem::DcMemory m;
    History h(m);
    m.set_qacr(0, 12);
    m.set_qacr(1, 12);
    m.write32(0x8c0000e0, 11);
    m.write32(0x8c000100, 22);
    const auto initial = h.reset(-1, empty_devices());
    for (unsigned step = 1; step <= 2; ++step) {
        h.begin();
        if (step == 1)
            m.write8(0xac0000fc, 1);
        m.write32(0xe0000020, step);
        m.write32(0xe0000000, step + 2);
        m.sq_flush(0xe10000e0);
        m.sq_flush(0xe1000100);
        CHECK(m.read32(0x8c0000e0) == step);
        CHECK(m.read32(0x8c000100) == step + 2);
        if (step == 1)
            h.commit(empty_devices());
        else
            h.discard();
    }
    CHECK(m.read32(0x8c0000e0) == 1);
    CHECK(m.read32(0x8c000100) == 3);
    h.rewind(initial);
    CHECK(m.read32(0x8c0000e0) == 11);
    CHECK(m.read32(0x8c000100) == 22);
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

TEST_CASE("grouped RAM accesses share a saved block across aliases for one step only") {
    mem::DcMemory m;
    History h(m);
    constexpr auto addr = 0x8c0000f8u;
    constexpr auto alias = 0xac0000f8u;
    m.write32(addr, 11);
    m.write32(addr + 4, 22);
    m.write32(addr + 8, 33);
    const auto start = h.reset(-1, empty_devices());
    h.begin();
    CHECK((m.ram_group<8, 4, false>(alias) != nullptr));
    CHECK((m.ram_group<8, 4, true>(alias) == nullptr));
    m.write32(addr, 44);  // Scalar fallback captures the original block.
    auto* p = m.ram_group<8, 4, true>(alias);
    REQUIRE(p != nullptr);
    CHECK(m.group_read<std::uint32_t>(p) == 44);
    m.group_write<std::uint32_t>(p + 4, 0x12345678u);
    m.group_write<std::uint16_t>(p + 6, 0xabcd);
    CHECK(m.group_read<std::uint8_t>(p + 7) == 0xab);
    CHECK(m.read32(0x0c0000fc) == 0xabcd5678u);
    CHECK((m.ram_group<8, 4, true>(addr + 4) == nullptr));
    m.write32(addr + 8, 55);
    h.commit(empty_devices());
    h.begin();
    CHECK((m.ram_group<8, 4, true>(addr) == nullptr));
    m.write32(alias + 4, 66);
    h.discard();
    CHECK(m.read32(addr + 4) == 0xabcd5678u);
    h.rewind(start);
    CHECK(m.read32(addr) == 11);
    CHECK(m.read32(addr + 4) == 22);
    CHECK(m.read32(addr + 8) == 33);
}

TEST_CASE("grouped RAM guards reject mirror wrap, non-RAM and observed accesses") {
    mem::DcMemory m;
    constexpr auto addr = 0x8cfffff8u;
    CHECK((m.ram_group<8, 4, true>(addr) == nullptr));
    History h(m);
    h.reset(-1, empty_devices());
    h.begin();
    m.write32(addr, 11);
    CHECK((m.ram_group<8, 4, true>(addr) != nullptr));
    CHECK((m.ram_group<8, 4, false>(addr + 4) == nullptr));
    CHECK((m.ram_group<8, 4, true>(addr - 2) == nullptr));
    CHECK((m.ram_group<8, 4, false>(0x04000000) == nullptr));
    CHECK((m.ram_group<8, 4, true>(0xe0000000) == nullptr));
    m.hash_writes = true;
    CHECK((m.ram_group<8, 4, true>(addr) == nullptr));
    m.hash_writes = false;
    m.journaling = true;
    CHECK((m.ram_group<8, 4, false>(addr) == nullptr));
    CHECK((m.ram_group<8, 4, true>(addr) == nullptr));
    m.journaling = false;
    m.disable_fast_writes();
    CHECK((m.ram_group<8, 4, true>(addr) == nullptr));
    CHECK((m.ram_group<8, 4, false>(addr) != nullptr));
    h.discard();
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
