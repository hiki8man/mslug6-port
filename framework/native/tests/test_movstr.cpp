#include <array>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/mem/write_watch.h"

#include "doctest.h"
#include "native/helpers.h"
#include "native/movstr.h"

namespace {

using dream::mem::DcMemory;
using dream::native::try_movstr;
using dream::sh4::Ctx;

constexpr std::uint32_t kTable = 0x8c000500u;
constexpr std::uint32_t kSrc = 0x8c000800u;
constexpr std::uint32_t kDst = 0xac0003f8u;
constexpr std::uint32_t kSp = 0x8c001004u;
constexpr std::uint32_t kSaved = 0xcafebabeu;

Ctx setup(DcMemory& m, unsigned bytes) {
    Ctx c{};
    c.r[0] = bytes;
    c.r[1] = kDst;
    c.r[2] = kSrc;
    c.r[3] = kSaved;
    c.r[15] = kSp;
    c.pc = 0x8c002000;
    c.pr = c.pc + 4;
    c.t = 1;
    c.cycles = 17;
    c.next_event = c.cycles + 10 + bytes / 2 + 1;
    m.write32(kTable + bytes, kTable - 2 - bytes);
    for (unsigned i = 0; i < 16; ++i) m.write32(kSrc + 4 * i, 100 + i);
    return c;
}

TEST_CASE("SHC movstr preserves the jump delay load, register tail and stack spill") {
    DcMemory m;
    for (unsigned n = 4; n <= 64; n += 4) {
        CAPTURE(n);
        auto c = setup(m, n);
        m.write32(kSp - 4, 0);
        m.write32(kDst + n, 0xfeedface);
        auto expected = c;
        expected.r[0] = n == 4 ? 0 : 101;
        expected.cycles += 10 + n / 2;
        REQUIRE(try_movstr(c, m, kTable, (n & 4) != 0));
        CHECK(std::memcmp(&c, &expected, sizeof(c)) == 0);
        CHECK(m.read32(kSp - 4) == kSaved);
        for (unsigned i = 0; i < n / 4; ++i) CHECK(m.read32(kDst + i * 4) == 100 + i);
        CHECK(m.read32(kDst + n) == 0xfeedface);
    }
}

TEST_CASE("SHC movstr reads one word ahead even across RAM mirrors and stack aliases") {
    DcMemory m;
    auto c = setup(m, 16);
    constexpr auto alias = 0xad000800u;  // Same physical bytes as kSrc.
    SUBCASE("destination four bytes higher does not change the final R0") {
        c.r[1] = alias + 4;
        REQUIRE(try_movstr(c, m, kTable, false));
        CHECK(c.r[0] == 101);
        CHECK(m.read32(kSrc + 4) == 100);
    }
    SUBCASE("one overlapping word is protected by the pending load") {
        c.r[1] = alias - 4;
        REQUIRE(try_movstr(c, m, kTable, false));
        for (unsigned i = 0; i < 4; ++i) CHECK(m.read32(kSrc - 4 + 4 * i) == 100 + i);
    }
    SUBCASE("two overlapping words propagate the preceding stores") {
        c.r[1] = alias - 8;
        REQUIRE(try_movstr(c, m, kTable, false));
        CHECK(c.r[0] == 103);
        for (unsigned i = 0; i < 4; ++i) CHECK(m.read32(kSrc - 8 + 4 * i) == 102 + i % 2);
    }
    SUBCASE("stack push precedes the first source load") {
        c.r[15] = alias + 16;
        REQUIRE(try_movstr(c, m, kTable, false));
        CHECK(m.read32(kDst + 12) == kSaved);
    }
    SUBCASE("RTS delay slot pops the updated word") {
        c.r[1] = 0xac001000u;
        REQUIRE(try_movstr(c, m, kTable, false));
        CHECK(c.r[3] == 100);
        CHECK(c.r[15] == kSp);
    }
}

TEST_CASE("SHC movstr rejects deadlines, invalid jumps and unsafe memory before any writes") {
    DcMemory m;
    const auto reject = [&](Ctx c, bool odd, unsigned table = kTable) {
        const auto before = c;
        CHECK_FALSE(try_movstr(c, m, table, odd));
        CHECK(std::memcmp(&before, &c, sizeof(c)) == 0);
        CHECK(m.read32(kDst) == 0);
        CHECK(m.read32(kSp - 4) == 0);
    };
    for (unsigned n = 4; n <= 64; n += 4) {
        auto c = setup(m, n);
        const bool odd = (n & 4) != 0;
        reject(c, !odd);
        for (auto t = c.cycles - 1; t < c.next_event; ++t) {
            auto limited = c;
            limited.next_event = t;
            reject(limited, odd);
        }
    }
    for (auto n : {0u, 1u, 6u, 68u, 72u}) reject(setup(m, n), (n & 4) != 0);

    auto c = setup(m, 8);
    for (auto addr : {kSrc + 1, 0x8cfffffcu, 0xa05f0000u, 0xe0000000u}) {
        auto invalid = c;
        invalid.r[1] = addr;
        reject(invalid, false);
        invalid = c;
        invalid.r[2] = addr;
        reject(invalid, false);
        reject(c, false, addr);
    }
    auto alias = c;
    alias.r[15] = 0xac00050cu;
    reject(alias, false);
    CHECK(m.read32(kTable + 8) == kTable - 10);
    m.journaling = true;
    reject(c, false);
    CHECK(m.journal.empty());
    m.journaling = false;
    m.hash_writes = true;
    reject(c, false);
    CHECK(m.writes_hashed == 0);
    m.hash_writes = false;
    m.watch_lo = 0;
    m.watch_hi = 0x10000;
    m.on_watch_write = [](std::uint32_t, std::uint32_t, unsigned) {};
    reject(c, false);
    m.on_watch_write = {};
    dream::native::set_enabled(false);
    reject(c, false);
    dream::native::set_enabled(true);
    m.write32(kTable + 8, kTable - 6);
    reject(c, false);
    CHECK(m.faults().total() == 0);
}

#if defined(DREAM_NETPLAY) && !defined(AW_AOT_CLIENT)
TEST_CASE("SHC movstr captures the stack then both destination blocks in descending order") {
    using dream::mem::Bank;
    using dream::mem::WriteWatch;
    struct Log : WriteWatch {
        std::uint64_t seen = 0;
        std::array<unsigned, 3> indices{};
        std::array<std::array<std::uint8_t, block>, 3> saved{};
        unsigned count = 0;
        void capture(Bank bank, unsigned index) override {
            if (bank == Bank::Ram && count < indices.size()) {
                indices[count] = index;
                std::memcpy(saved[count].data(), ranges[0].base + index * block, block);
            }
            ++count;
        }
    } log;
    DcMemory m;
    auto c = setup(m, 16);
    const auto before = c;
    log.ranges[0] = {m.ram(), 64 * WriteWatch::block, &log.seen};
    auto* previous = WriteWatch::active;
    WriteWatch::active = &log;
    const bool hit = try_movstr(c, m, kTable, false);
    WriteWatch::active = previous;
    REQUIRE(hit);
    REQUIRE(log.count == 3);
    CHECK(log.indices[0] == 16);
    CHECK(log.indices[1] == 4);
    CHECK(log.indices[2] == 3);
    for (unsigned i = 0; i < log.count; ++i)
        std::memcpy(m.ram() + log.indices[i] * WriteWatch::block, log.saved[i].data(),
                    WriteWatch::block);
    CHECK(m.read32(kSp - 4) == 0);
    for (unsigned i = 0; i < 4; ++i) CHECK(m.read32(kDst + 4 * i) == 0);
    auto replay = before;
    REQUIRE(try_movstr(replay, m, kTable, false));
    CHECK(std::memcmp(&replay, &c, sizeof(c)) == 0);
    CHECK(m.read32(kSp - 4) == kSaved);
    for (unsigned i = 0; i < 4; ++i) CHECK(m.read32(kDst + 4 * i) == 100 + i);
}
#endif

}  // namespace
