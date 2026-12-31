#include <cstdint>
#include <cstring>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/pvr/draw_trace.h"

#include "doctest.h"
#include "native/helpers.h"
#include "native/ninja.h"
#include "native/sdk.h"

namespace {

using dream::mem::DcMemory;
using dream::native::ninja::Fallback;
using dream::native::ninja::polygon_strip;
using dream::native::ninja::texture_ex_quad;
using dream::native::ninja::texture_hex_quad;
using dream::native::timing::Path;
using dream::sh4::Ctx;

// Synthetic timing profiles exercise a taken exit, repeated bodies and a
// deferred finalizer. They need not match the estimates of any particular game.
constexpr Path kEx{9, 1, 10, 13};
constexpr Path kHEx{10, 1, 11, 14};
constexpr Path kPolygon{7, 1, 9, 12};
namespace sdk = dream::native::sdk;

constexpr std::uint32_t kInput = 0x8c002004u;
constexpr std::uint32_t kQueue = 0xe00000e0u;  // SQ1, then SQ0 in a new rollback block
constexpr std::uint32_t kOutput = 0x0c0000e0u;
constexpr std::uint32_t kContinue = 0xe0000000u;
constexpr std::uint32_t kEnd = 0xf0000000u;

template <bool Enabled>
struct SqMode {
    SqMode() { DcMemory::set_sq_run_enabled(Enabled); }
    ~SqMode() { DcMemory::set_sq_run_enabled(false); }
};

std::uint32_t payload(unsigned i) {
    return 0x7fc00001u + 0x01234567u * i;
}

Ctx prepare(DcMemory& m, unsigned words, std::uint32_t queue = kQueue, std::uint32_t input = kInput,
            unsigned count = 4) {
    Ctx c{};
    for (unsigned i = 0; i < 16; ++i) c.r[i] = 0xabcdef00u + i;
    c.r[0] = queue + (words == 7 ? 32 : 28);
    c.r[1] = count;
    c.r[2] = input;
    c.r[3] = kContinue;
    c.cycles = 300;
    c.next_event = 1000;
    c.sr = 0x42;
    c.pr = 0x1234;
    c.pc = 0x4321;
    for (unsigned i = 0; i < count * words; ++i) m.write32(input + 4 * i, payload(i));
    for (unsigned i = 0; i < 2; ++i) {
        m.set_qacr(i, 12);
        m.sq_write32(queue + 32 * i + 28, 0xdead0000u + i);
    }
    return c;
}

TEST_CASE_TEMPLATE("Ninja Ex and HEx preserve ordered bursts and tail state for all strips", Mode,
                   SqMode<false>, SqMode<true>) {
    Mode mode;
    DcMemory m;
    for (unsigned words : {6u, 7u}) {
        const auto draw = words == 6 ? texture_ex_quad : texture_hex_quad;
        const auto& path = words == 6 ? kEx : kHEx;
        for (unsigned count : {3u, 4u, 5u, 8u, 12u, 17u}) {
            CAPTURE(words);
            CAPTURE(count);
            const auto offset = 32 * (count % 2);
            const auto queue = kQueue + offset;
            const auto output = kOutput + offset;
            auto c = prepare(m, words, queue, kInput, count);
            const auto charged = count * path[0] + path[1] + (count - 1) * path[2];
            c.next_event = c.cycles + charged + path[3];
            auto reason = Fallback::None;
            const auto before = c;
            CHECK_FALSE(draw(c, m, path, &reason));
            CHECK(reason == Fallback::Budget);
            CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
            ++c.next_event;
            auto expected = c;
            expected.r[0] = queue + 32 * (count - 1);
            expected.r[1] = 0;
            expected.r[2] += 4 * count * words;
            expected.r[3] = kEnd;
            for (unsigned i = 0; i < words; ++i)
                expected.r[4 + i] = payload((count - 1) * words + i);
            expected.t = 1;
            expected.cycles += charged;
            m.write32(output - 4, 0x11223344u);
            m.write32(output + 32 * count, 0x55667788u);
            REQUIRE(draw(c, m, path, &reason));
            CHECK(reason == Fallback::None);
            CHECK(std::memcmp(&c, &expected, sizeof(c)) == 0);
            for (unsigned i = 0; i < count; ++i) {
                const auto slot = output + 32 * i;
                CHECK(m.read32(slot) == (i + 1 == count ? kEnd : kContinue));
                for (unsigned j = 0; j < words; ++j)
                    CHECK(m.read32(slot + 4 + 4 * j) == payload(words * i + j));
                if (words == 6)
                    CHECK(m.read32(slot + 28) == 0xdead0000u + (i % 2));
                if (i + 2 >= count)
                    for (unsigned j = 0; j < 32; j += 4)
                        CHECK(m.read32(queue + 32 * i + j) == m.read32(slot + j));
            }
            CHECK(m.read32(output - 4) == 0x11223344u);
            CHECK(m.read32(output + 32 * count) == 0x55667788u);
            CHECK(m.faults().total() == 0);
        }
    }
}

TEST_CASE_TEMPLATE("Ninja stages one vertex at a time when source and SQ output alias", Mode,
                   SqMode<false>, SqMode<true>) {
    Mode mode;
    DcMemory m;
    for (unsigned count : {4u, 12u}) {
        auto c = prepare(m, 6, kQueue, 0xad0000e0u, count);
        REQUIRE(texture_ex_quad(c, m, kEx));
        // The first burst overwrites the first two words of the next vertex.
        CHECK(m.read32(kOutput + 36) == payload(5));
        CHECK(m.read32(kOutput + 40) == 0xdead0000u);
        CHECK(m.read32(kOutput + 44) == payload(8));
    }
}

TEST_CASE("Ninja takes new loop and exit charges from the binding") {
    DcMemory m;
    auto c = prepare(m, 6);
    constexpr Path costs{8, 1, 9, 14};
    constexpr auto charged = 4 * 8 + 1 + 3 * 9;
    const auto begin = c.cycles;
    c.next_event = begin + charged + 14;
    CHECK_FALSE(texture_ex_quad(c, m, costs));
    CHECK_FALSE(texture_ex_quad(c, m, Path{1, 2, 3}));
    CHECK(c.cycles == begin);
    CHECK(m.read32(kOutput) == 0u);
    ++c.next_event;
    REQUIRE(texture_ex_quad(c, m, costs));
    CHECK(c.cycles == begin + charged);
    CHECK(c.cycles + costs[3] + 1 == c.next_event);
}

TEST_CASE("Timing path refuses empty and overflowing budgets") {
    Ctx c{};
    c.next_event = 120;
    constexpr Path wide{UINT32_MAX, UINT32_MAX};
    static_assert(wide.total() == 2ull * UINT32_MAX);
    CHECK_FALSE(wide.fits(c));
    CHECK_FALSE(wide.fits(c, 0));
    CHECK_FALSE(Path{}.fits(c, 1));
    c.next_event = UINT64_MAX;
    c.cycles = c.next_event - 1;
    CHECK_FALSE(wide.fits(c, 1));
    CHECK_FALSE(wide.fits(c));
    c.cycles = c.next_event - wide.total() - 1;
    CHECK(wide.fits(c));
}

TEST_CASE_TEMPLATE("Ninja polygon strips keep separate end flags, UV holes and per-queue padding",
                   Mode, SqMode<false>, SqMode<true>) {
    Mode mode;
    DcMemory m;
    auto c = prepare(m, 4);
    for (unsigned i = 0; i < 2; ++i) {
        m.sq_write32(kQueue + 32 * i + 16, 0x76540000u + i);
        m.sq_write32(kQueue + 32 * i + 20, 0x12340000u + i);
    }
    unsigned first = 0;
    for (unsigned count : {3u, 4u, 5u, 8u, 12u, 17u}) {
        CAPTURE(count);
        for (unsigned i = 4 * first; i < 4 * (first + count); ++i)
            m.write32(kInput + 4 * i, payload(i));
        c.r[0] = kQueue + 32 * first + 28;
        c.r[1] = count;
        c.r[3] = kContinue;
        const auto charged = count * kPolygon[0] + kPolygon[1] + (count - 1) * kPolygon[2];
        const auto budget = charged + kPolygon[3];
        for (unsigned delta = 0; delta <= budget; ++delta) {
            c.next_event = c.cycles + delta;
            const auto before = c;
            auto reason = Fallback::None;
            CHECK_FALSE(polygon_strip(c, m, kPolygon, &reason));
            CHECK(reason == Fallback::Budget);
            CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
        }
        ++c.next_event;
        auto expected = c;
        const auto last = first + count - 1;
        expected.r[0] = kQueue + 32 * last;
        expected.r[1] = 0;
        expected.r[2] += 16 * count;
        expected.r[3] = kEnd;
        for (unsigned i = 0; i < 4; ++i) expected.r[4 + i] = payload(4 * last + i);
        expected.t = 1;
        expected.cycles += charged;
        REQUIRE(polygon_strip(c, m, kPolygon));
        CHECK(std::memcmp(&c, &expected, sizeof(c)) == 0);
        for (unsigned i = first; i <= last; ++i) {
            const auto slot = kOutput + 32 * i;
            CHECK(m.read32(slot) == (i == last ? kEnd : kContinue));
            for (unsigned j = 0; j < 3; ++j)
                CHECK(m.read32(slot + 4 + 4 * j) == payload(4 * i + j));
            CHECK(m.read32(slot + 16) == 0x76540000u + i % 2);
            CHECK(m.read32(slot + 20) == 0x12340000u + i % 2);
            CHECK(m.read32(slot + 24) == payload(4 * i + 3));
            CHECK(m.read32(slot + 28) == 0xdead0000u + i % 2);
        }
        first += count;
        CHECK(m.read32(kOutput + 32 * first) == 0u);
    }
}

TEST_CASE("Ninja rejects unsupported entries and every deadline through the final call") {
    DcMemory m;
    for (unsigned words : {4u, 6u, 7u}) {
        CAPTURE(words);
        const auto draw = words == 4   ? polygon_strip
                          : words == 6 ? texture_ex_quad
                                       : texture_hex_quad;
        const auto& path = words == 4 ? kPolygon : words == 6 ? kEx : kHEx;
        const auto c = prepare(m, words);
        const auto reject = [&](Ctx input, Fallback why) {
            const auto before = input;
            auto reason = Fallback::None;
            CHECK_FALSE(draw(input, m, path, &reason));
            CHECK(reason == why);
            CHECK(std::memcmp(&input, &before, sizeof(input)) == 0);
        };
        dream::native::set_enabled(false);
        reject(c, Fallback::Disabled);
        dream::native::set_enabled(true);
        sdk::set_enabled(sdk::Module::Ninja, false);
        reject(c, Fallback::Disabled);
        sdk::set_enabled(sdk::Module::Ninja, true);
        auto bad = c;
        for (unsigned count : {0u, 1u, 2u, DcMemory::kRamSize / 32 + 1, UINT32_MAX}) {
            bad.r[1] = count;
            reject(bad, Fallback::Arguments);
        }
        // Only the final vertex is outside the validated range.
        bad.r[1] = 12;
        bad.r[2] = 0x8d000000u - 11 * words * 4;
        reject(bad, Fallback::Source);
        bad.r[2] = kInput;
        bad.r[0] = 0xe4000000u - 11 * 32 + (words == 7 ? 32 : 28);
        reject(bad, Fallback::Destination);
        bad = c;
        bad.r[3] = kEnd;
        reject(bad, Fallback::Arguments);
        bad = c;
        bad.r[0] -= 4;
        reject(bad, Fallback::Destination);
        bad = c;
        for (auto addr : {kInput + 2, 0x8cfffffcu, 0xe0000000u, 0x005f8000u}) {
            bad.r[2] = addr;
            reject(bad, Fallback::Source);
        }
        bad = c;
        const auto budget = words == 4 ? 68u : words == 6 ? 80u : 88u;
        for (auto t = c.cycles - 1; t <= c.cycles + budget; ++t) {
            bad.next_event = t;
            reject(bad, Fallback::Budget);
        }
        bad.next_event = UINT64_MAX;
        bad.cycles = UINT64_MAX - 10;
        reject(bad, Fallback::Budget);
        m.hash_writes = true;
        reject(c, Fallback::Tracing);
        m.hash_writes = false;
        m.journaling = true;
        reject(c, Fallback::Tracing);
        m.journaling = false;
        m.set_qacr(0, 16);
        reject(c, Fallback::Destination);
        CHECK(m.writes_hashed == 0u);
        CHECK(m.journal.empty());
        CHECK(m.faults().total() == 0);
        for (unsigned i = 0; i < 128; i += 4) CHECK(m.read32(kOutput + i) == 0u);
        for (unsigned i = 0; i < 64; i += 4)
            CHECK(m.read32(kQueue + i) == (i % 32 == 28 ? 0xdead0000u + i / 32 : 0u));
    }
}

TEST_CASE("SQ runs require opt-in and a single unobserved RAM mapping") {
    DcMemory m;
    unsigned calls = 0;
    const auto stage = [&](unsigned i) {
        ++calls;
        m.sq_write32(kQueue + i * 32, payload(i));
    };
    m.set_qacr(0, 12);
    m.set_qacr(1, 12);
    CHECK_FALSE(m.try_sq_ram_run(kQueue, 4, stage));
    SqMode<true> mode;
    CHECK_FALSE(m.try_sq_ram_run(kQueue + 1, 4, stage));
    CHECK_FALSE(m.try_sq_ram_run(0xe0ffffe0u, 4, stage));
    CHECK_FALSE(m.try_sq_ram_run(0xe3ffffe0u, 4, stage));
    CHECK_FALSE(m.try_sq_ram_run(kQueue, UINT32_MAX, stage));
    m.set_qacr(0, 16);
    CHECK_FALSE(m.try_sq_ram_run(kQueue, 4, stage));
    m.set_qacr(0, 12);
    m.journaling = true;
    CHECK_FALSE(m.try_sq_ram_run(kQueue, 4, stage));
    m.journaling = false;
    m.hash_writes = true;
    CHECK_FALSE(m.try_sq_ram_run(kQueue, 4, stage));
    m.hash_writes = false;
    m.watch_lo = 0;
    m.watch_hi = 0x10000;
    m.on_watch_write = [](std::uint32_t, std::uint32_t, unsigned) {};
    CHECK_FALSE(m.try_sq_ram_run(kQueue, 4, stage));
    m.on_watch_write = {};
#if !defined(DREAM_NO_DRAW_TRACE) || defined(DREAM_NINJA_LIVE)
    {
        using Trace = dream::pvr::DrawTrace;
        Trace trace([](void*, Trace::Event, std::span<const std::uint32_t>,
                       std::span<const std::byte>) noexcept {},
                    nullptr);
        REQUIRE(trace.good());
        CHECK_FALSE(m.try_sq_ram_run(kQueue, 4, stage));
    }
#endif
    CHECK(calls == 0);
    REQUIRE(m.try_sq_ram_run(kQueue, 4, stage));
    CHECK(calls == 4);
    for (unsigned i = 0; i < 4; ++i) CHECK(m.read32(kOutput + 32 * i) == payload(i));
    CHECK(m.sq_tlb_flushes == 0);
    CHECK(m.sq_tlb_misses == 0);
}

TEST_CASE("SQ runs reuse only the current UTLB page and preserve the saved hint") {
    DcMemory m;
    SqMode<true> mode;
    constexpr unsigned queue = 0xe0000000u;
    m.write32(0xf6000300u, queue | 0x100u);
    m.write32(0xf7000300u, 0x0c010100u);
    m.write32(0xf6000400u, queue | 0x500u);
    m.write32(0xf7000400u, 0x0c020100u);
    m.write32(0xff000010u, 1);
    m.sq_flush(queue);  // warm entry 3
    dream::Checkpoint before;
    m.utlb().capture(before);
    unsigned calls = 0;
    const auto stage = [&](unsigned i) {
        CHECK(m.sq_tlb_flushes == i + 1);
        ++calls;
        m.sq_write32(queue + i * 32, payload(i));
    };
    CHECK_FALSE(m.try_sq_ram_run(queue + 0x3c0, 4, stage));  // crosses pages
    CHECK_FALSE(m.try_sq_ram_run(queue + 0x400, 4, stage));  // changes hint
    CHECK_FALSE(m.try_sq_ram_run(queue + 0x800, 4, stage));  // unmapped
    CHECK(calls == 0);
    REQUIRE(m.try_sq_ram_run(queue, 4, stage));
    CHECK(calls == 4);
    CHECK(m.sq_tlb_flushes == 5);
    CHECK(m.sq_tlb_misses == 0);
    for (unsigned i = 0; i < 4; ++i) CHECK(m.read32(0x0c010000u + 32 * i) == payload(i));
    dream::Checkpoint after;
    m.utlb().capture(after);
    CHECK(*before.image() == *after.image());
}

TEST_CASE_TEMPLATE("SQ preflight checks both queues, all mapped pages and the UTLB hint", Mode,
                   SqMode<false>, SqMode<true>) {
    Mode mode;
    DcMemory m;
    constexpr auto queue = 0xe00003c0u;
    auto c = prepare(m, 7, queue);
    CHECK_FALSE(m.sq_maps_to_ram(queue, 0));
    CHECK_FALSE(m.sq_maps_to_ram(queue + 4, 1));
    CHECK_FALSE(m.sq_maps_to_ram(0x8c000000u, 1));
    CHECK_FALSE(m.sq_maps_to_ram(0xe3ffffa0u, 4));
    CHECK(m.sq_maps_to_ram(0xe3ffff80u, 4));
    m.set_qacr(1, 16);
    CHECK(m.sq_maps_to_ram(queue, 1));
    CHECK_FALSE(m.sq_maps_to_ram(queue, 2));
    // Two adjacent 1 KiB pages. The last two PREFs would reach a device.
    m.write32(0xf6000300u, 0xe0000100u);
    m.write32(0xf7000300u, 0x0c010100u);
    m.write32(0xf6000400u, 0xe0000500u);
    m.write32(0xf7000400u, 0x10000100u);
    m.write32(0xff000010u, 1);
    dream::Checkpoint before;
    m.utlb().capture(before);
    CHECK(m.sq_maps_to_ram(queue, 2));
    CHECK_FALSE(m.sq_maps_to_ram(queue, 4));
    CHECK_FALSE(texture_hex_quad(c, m, kHEx));
    dream::Checkpoint after;
    m.utlb().capture(after);
    CHECK(*before.image() == *after.image());
    CHECK(m.sq_tlb_flushes == 0);
    CHECK(m.sq_tlb_misses == 0);
    CHECK(m.read32(0x0c0103c0u) == 0u);
    m.write32(0xf7000400u, 0x0c020100u);
    REQUIRE(texture_hex_quad(c, m, kHEx));
    CHECK(m.sq_tlb_flushes == 4);
    CHECK(m.read32(0x0c0103c0u) == kContinue);
    CHECK(m.read32(0x0c020000u) == kContinue);
    CHECK(m.read32(0x0c020020u) == kEnd);
    CHECK(m.faults().total() == 0);

    // On an unmapped page the runtime uses the selected QACR for each burst.
    c = prepare(m, 6, 0xe0010000u);
    REQUIRE(texture_ex_quad(c, m, kEx));
    CHECK(m.sq_tlb_misses == 4);
    CHECK(m.read32(0x0c010060u) == kEnd);
}

#ifdef DREAM_NETPLAY
TEST_CASE_TEMPLATE("Ninja SQ bursts save the original bytes of both dirty rollback blocks", Mode,
                   SqMode<false>, SqMode<true>) {
    Mode mode;
    using dream::mem::Bank;
    using dream::mem::WriteWatch;
    struct Watch final : WriteWatch {
        std::uint64_t seen = 0;
        std::uint8_t saved[2][WriteWatch::block]{};
        unsigned count = 0;
        void capture(Bank bank, unsigned index) override {
            ++count;
            if (bank == Bank::Ram && index < 2)
                std::memcpy(saved[index], this->ranges[0].base + index * WriteWatch::block,
                            WriteWatch::block);
        }
    } watch;
    DcMemory m;
    auto c = prepare(m, 6);
    std::memset(m.ram(), 0x99, sizeof(watch.saved));
    watch.ranges[0] = {m.ram(), sizeof(watch.saved), &watch.seen};
    auto* previous = WriteWatch::active;
    WriteWatch::active = &watch;
    const auto ok = texture_ex_quad(c, m, kEx);
    WriteWatch::active = previous;
    REQUIRE(ok);
    CHECK(watch.count == 2);
    CHECK(watch.seen == 3);
    CHECK(m.read32(kOutput) == kContinue);
    CHECK(m.read32(kOutput + 96) == kEnd);
    std::uint8_t expected[sizeof(watch.saved)];
    std::memset(expected, 0x99, sizeof(expected));
    CHECK(std::memcmp(expected, watch.saved, sizeof(expected)) == 0);
}
#endif

}  // namespace
