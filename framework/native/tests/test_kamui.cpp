#include <array>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "native/kamui.h"
#include "native/sdk.h"

namespace {

using dream::mem::DcMemory;
using dream::native::kamui::mem_copy;
using dream::native::timing::Path;
using dream::sh4::Ctx;
namespace sdk = dream::native::sdk;

// Distinct block costs catch a swapped pair of alignment branches.
constexpr Path kTiming{7, 4, 3, 8, 5, 3, 11, 6, 3, 11, 7, 4};

Ctx setup(unsigned n) {
    Ctx c{};
    c.r[4] = 0xa4000ff8;
    c.r[5] = 0x8c000100;
    c.r[6] = n;
    c.pr = 1234;
    c.pc = 5678;
    c.cycles = 10;
    c.next_event = 100000;
    return c;
}

TEST_CASE("Kamui copy preserves register tails, page crossings and the exact cycle budget") {
    DcMemory dc;
    auto* data = dc.ram() + 256;
    for (unsigned i = 0; i < 32; ++i) data[i] = static_cast<std::uint8_t>(0x80 + i);
    for (const auto [n, cycles, r0] : {std::array<unsigned, 3>{16, 18, 0xac000ff8},
                                       {12, 26, 0x8b8a8988},
                                       {10, 44, 0xffff8988},
                                       {9, 78, 0xffffff88}}) {
        auto c = setup(n);
        const auto initial = c;
        auto* output = dc.vram() + 4088;
        std::memset(output - 1, 0x51, 34);
        dc.take_vram_pages();
        for (unsigned t = 0; t <= cycles; ++t) {
            c.next_event = c.cycles + t;
            const auto before = c;
            REQUIRE_FALSE(mem_copy(c, dc, kTiming));
            CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
        }
        CHECK(dc.take_vram_pages().none());
        CHECK(output[0] == 0x51);
        c.next_event++;
        REQUIRE(mem_copy(c, dc, kTiming));
        auto expected = initial;
        expected.next_event = c.next_event;
        expected.cycles += cycles;
        expected.r[0] = r0;
        expected.r[4] += n;
        expected.r[5] += n;
        expected.r[6] = 0;
        expected.t = true;
        if (n == 16)
            std::memcpy(expected.fr, data + 8, 8);
        CHECK(std::memcmp(&c, &expected, sizeof(c)) == 0);
        CHECK(std::memcmp(data, output, n) == 0);
        CHECK(output[-1] == 0x51);
        CHECK(output[n] == 0x51);
        const auto pages = dc.take_vram_pages();
        CHECK(pages.count() == 2);
        CHECK(pages[0]);
        CHECK(pages[1]);
    }
}

TEST_CASE("Kamui misses leave the original loop intact") {
    DcMemory dc;
    dc.take_vram_pages();
    const auto reject = [&](Ctx c, const Path& timing = kTiming) {
        const auto before = c;
        CHECK_FALSE(mem_copy(c, dc, timing));
        CHECK(std::memcmp(&before, &c, sizeof(c)) == 0);
        CHECK(dc.take_vram_pages().none());
    };
    reject(setup(0));
    reject(setup(8), Path{1});
    auto c = setup(64);
    c.fpscr = dream::sh4::FPSCR_SZ;
    reject(c);
    for (auto dst : {0xa5000000u, 0xa47ffff8u, 0x8c000100u, 0xe0000000u}) {
        c = setup(64);
        c.r[4] = dst;
        reject(c);
    }
    for (auto src : {0x8cfffff8u, 0xa4000000u, 0xff000000u}) {
        c = setup(64);
        c.r[5] = src;
        reject(c);
    }
    dc.journaling = true;
    reject(setup(64));
    dc.journaling = false;
    dc.hash_writes = true;
    reject(setup(64));
    dc.hash_writes = false;
    sdk::set_enabled(sdk::Module::Kamui, false);
    reject(setup(64));
    sdk::set_enabled(sdk::Module::Kamui, true);
}

#ifdef DREAM_NETPLAY
TEST_CASE("Kamui captures original blocks and preserves the upload notification sequence") {
    using dream::mem::Bank;
    using dream::mem::WriteWatch;
    struct Log : WriteWatch {
        std::uint64_t seen = 0;
        unsigned captures = 0, uploads = 0;
        std::array<unsigned, 3> addresses{};
        std::array<std::uint8_t, 2 * block> saved{};
        void capture(Bank bank, unsigned index) override {
            if (bank == Bank::Vram && index < 2)
                std::memcpy(saved.data() + block * index, ranges[1].base + block * index, block);
            ++captures;
        }
        void upload(unsigned dest) override {
            if (uploads < addresses.size())
                addresses[uploads] = dest;
            ++uploads;
        }
    } log;
    DcMemory dc;
    std::memset(dc.vram(), 0xa5, log.saved.size());
    std::memset(dc.ram() + 256, 0x37, 144);
    log.ranges[1] = {dc.vram(), log.saved.size(), &log.seen};
    auto run = [&]() {
        auto c = setup(144);
        c.r[4] = 0xa40000f8;
        auto* previous = WriteWatch::active;
        WriteWatch::active = &log;
        const bool hit = mem_copy(c, dc, kTiming);
        WriteWatch::active = previous;
        REQUIRE(hit);
    };
    run();
    CHECK(log.captures == 2);
    CHECK(log.uploads == 3);
    CHECK(log.addresses[0] == 256);
    CHECK(log.addresses[1] == 320);
    CHECK(log.addresses[2] == 384);
    CHECK(dc.vram()[256] == 0x37);
    run();
    CHECK(log.captures == 2);
    for (auto byte : log.saved) REQUIRE(byte == 0xa5);
}
#endif

}  // namespace
