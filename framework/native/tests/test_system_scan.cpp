#include <array>
#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/mem/write_watch.h"

#include "doctest.h"
#include "native/helpers.h"
#include "native/system/scan.h"

namespace {

using dream::mem::DcMemory;
using dream::native::system::ScanKind;
using dream::native::system::try_empty_scan;
using dream::sh4::Ctx;

constexpr std::uint32_t kBase = 0x8c000400u;
constexpr std::uint32_t kSp = 0xac001008u;
constexpr unsigned kStackWindow = 0x1008 - 24;

Ctx entry(unsigned group) {
    Ctx c{};
    for (unsigned i = 0; i < 16; ++i) c.r[i] = 0xfeed0000u + i;
    c.r[4] = group < 3 ? group : 0x12345678u;
    c.r[15] = kSp;
    c.pr = 0x8c000100u;
    c.pc = 0x8c000200u;
    c.sr = 0x40000000u;
    c.cycles = 123;
    c.next_event = c.cycles + (group < 3 ? 466 : 370) + 1;
    return c;
}

ScanKind scanner(unsigned group) {
    if (group < 3)
        return ScanKind::Task02;
    return group == 3 ? ScanKind::Task3 : ScanKind::Task4;
}

TEST_CASE("syMng empty groups return the translated register and stack images") {
    DcMemory m;
    for (unsigned group = 0; group < 5; ++group) {
        CAPTURE(group);
        const auto table = kBase + group * 128;
        // All other groups have callbacks. Nonzero arguments alone are inert.
        for (unsigned i = 0; i < 5 * 16; ++i) {
            m.write32(kBase + 8 * i, i / 16 == group ? 0 : 1);
            m.write32(kBase + 8 * i + 4, i + 1);
        }
        std::memset(m.ram() + kStackWindow, 0xa5, 32);
        auto c = entry(group);
        auto expected = c;
        expected.r[0] = 0;
        expected.r[1] = expected.r[2] = expected.r[3] = 16;
        expected.t = 1;
        expected.cycles += group < 3 ? 466 : 370;
        REQUIRE(try_empty_scan(c, m, kBase, scanner(group)));
        CHECK(std::memcmp(&c, &expected, sizeof(c)) == 0);

        const auto frame = kSp - (group < 3 ? 20 : 16);
        CHECK(m.read32(frame - 4) == 0xa5a5a5a5u);
        CHECK(m.read32(frame) == 0);
        CHECK(m.read32(frame + 4) == 16);
        CHECK(m.read32(frame + 8) == table + 120);
        if (group < 3)
            CHECK(m.read32(frame + 12) == group);
        CHECK(m.read32(kSp - 4) == c.pr);
        CHECK(m.read32(kSp) == 0xa5a5a5a5u);
    }
}

TEST_CASE("syMng defers every interrupt boundary and every occupied slot before writing") {
    DcMemory m;
    std::array<std::uint8_t, 32> saved;
    saved.fill(0x5a);
    std::memcpy(m.ram() + kStackWindow, saved.data(), saved.size());
    const auto reject = [&](Ctx c, ScanKind kind) {
        const auto before = c;
        CHECK_FALSE(try_empty_scan(c, m, kBase, kind));
        CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
        CHECK(std::memcmp(m.ram() + kStackWindow, saved.data(), saved.size()) == 0);
    };
    for (unsigned group = 0; group < 5; ++group) {
        CAPTURE(group);
        auto c = entry(group);
        for (unsigned i = 0; i < 16; ++i) {
            const auto slot = kBase + group * 128 + i * 8;
            m.write32(slot, 1);
            reject(c, scanner(group));
            m.write32(slot, 0);
        }
        for (auto when = c.cycles - 1; when < c.next_event; ++when) {
            auto limited = c;
            limited.next_event = when;
            reject(limited, scanner(group));
        }
        c.cycles = UINT64_MAX - 5;
        c.next_event = UINT64_MAX;
        reject(c, scanner(group));
    }
}

TEST_CASE("syMng preflight rejects malformed groups, observed memory and mirrored aliases") {
    DcMemory m;
    const auto reject = [&](Ctx c, std::uint32_t base, ScanKind kind) {
        const auto before = c;
        CHECK_FALSE(try_empty_scan(c, m, base, kind));
        CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
        CHECK(m.read32(kSp - 4) == 0);
    };
    auto c = entry(0);
    c.r[4] = 3;
    reject(c, kBase, ScanKind::Task02);
    c.r[4] = 0;
    reject(c, kBase, static_cast<ScanKind>(255));
    for (auto base : {kBase + 1, 0x8cfffffcu, 0xa05f0000u}) reject(c, base, ScanKind::Task02);
    for (auto sp : {kSp - 1, 0x8d000004u, 0xe0000040u, 0xac000414u}) {
        c.r[15] = sp;
        reject(c, kBase, ScanKind::Task02);
    }
    CHECK(m.read32(kBase + 16) == 0);
    CHECK(m.faults().total() == 0);

    c = entry(0);
    m.journaling = true;
    reject(c, kBase, ScanKind::Task02);
    CHECK(m.journal.empty());
    m.journaling = false;
    m.hash_writes = true;
    reject(c, kBase, ScanKind::Task02);
    CHECK(m.writes_hashed == 0);
    m.hash_writes = false;
    m.watch_lo = 0;
    m.watch_hi = 0x10000;
    m.on_watch_write = [](std::uint32_t, std::uint32_t, unsigned) {};
    reject(c, kBase, ScanKind::Task02);
    m.on_watch_write = {};
    dream::native::set_enabled(false);
    reject(c, kBase, ScanKind::Task02);
    dream::native::set_enabled(true);
}

#if defined(DREAM_NETPLAY) && !defined(AW_AOT_CLIENT)
TEST_CASE("syMng keeps first touches and replay at every stack split, including unchanged words") {
    using dream::mem::Bank;
    using dream::mem::WriteWatch;
    struct Log : WriteWatch {
        std::uint64_t seen = 0;
        std::array<unsigned, 2> indices{};
        std::array<std::array<std::uint8_t, block>, 2> backup{};
        unsigned n = 0;
        void capture(Bank bank, unsigned index) override {
            if (bank == Bank::Ram && n < indices.size()) {
                indices[n] = index;
                std::memcpy(backup[n].data(), ranges[0].base + index * block, block);
            }
            ++n;
        }
    } log;
    DcMemory m;
    log.ranges[0] = {m.ram(), 64 * WriteWatch::block, &log.seen};
    auto* window = m.ram() + 15 * WriteWatch::block;
    std::array<std::uint8_t, 2 * WriteWatch::block> before, result;
    for (unsigned group = 0; group < 5; ++group) {
        const unsigned size = group < 3 ? 20 : 16;
        for (unsigned split = 0; split <= size; split += 4) {
            CAPTURE(group);
            CAPTURE(split);
            std::memset(window, 0x5a, before.size());
            auto original = entry(group);
            original.r[15] = 0xac001000u + split;
            // Second round starts with the exact final stack image.
            for (unsigned round = 0; round < 2; ++round) {
                auto c = original, replay = original;
                std::memcpy(before.data(), window, before.size());
                log.n = 0;
                log.seen = 0;
                auto* previous = WriteWatch::active;
                WriteWatch::active = &log;
                const auto hit = try_empty_scan(c, m, kBase, scanner(group));
                WriteWatch::active = previous;
                REQUIRE(hit);
                REQUIRE(log.n == (split && split < size ? 2u : 1u));
                CHECK(log.indices[0] == (split ? 16u : 15u));
                if (log.n == 2)
                    CHECK(log.indices[1] == 15);
                std::memcpy(result.data(), window, result.size());
                if (round)
                    CHECK(before == result);
                for (unsigned i = 0; i < log.n; ++i)
                    std::memcpy(m.ram() + log.indices[i] * WriteWatch::block, log.backup[i].data(),
                                WriteWatch::block);
                CHECK(std::memcmp(before.data(), window, before.size()) == 0);
                REQUIRE(try_empty_scan(replay, m, kBase, scanner(group)));
                CHECK(std::memcmp(&c, &replay, sizeof(c)) == 0);
                CHECK(std::memcmp(result.data(), window, result.size()) == 0);
            }
        }
    }
}
#endif

}  // namespace
