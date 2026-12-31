#include <array>
#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/mem/write_watch.h"

#include "doctest.h"
#include "native/sdk.h"
#include "native/system/bulk.h"

namespace {

using dream::mem::DcMemory;
using dream::native::bulk::Op;
using dream::native::bulk::try_bulk;
using dream::sh4::Ctx;
namespace sdk = dream::native::sdk;
constexpr unsigned src = 0x8c001000, dst = 0xac002000, sp = 0x8c003000;

Ctx setup(unsigned n) {
    Ctx c{};
    c.cycles = 100;
    c.next_event = 100000;
    c.r[4] = dst;
    c.r[5] = src;
    c.r[6] = n;
    c.r[15] = sp;
    return c;
}

TEST_CASE("syMem uses element counts, preserves FP payloads and charges the exact loop") {
    DcMemory m;
    for (unsigned i = 0; i < 16; ++i) m.write32(src + 4 * i, 0x7f8080feu + (i << 8));
    for (auto op : {Op::Copy1, Op::Copy2, Op::Copy4, Op::Copy32}) {
        const auto width = op == Op::Copy32 ? 32u : 1u << static_cast<unsigned>(op);
        auto c = setup(2);
        c.r[0] = 42;
        REQUIRE(try_bulk(c, m, op));
        CHECK(c.r[4] == dst + 2 * width);
        CHECK(c.r[5] == src + 2 * width);
        CHECK(c.r[6] == 0);
        CHECK(c.t == 1);
        CHECK(c.cycles == (width == 32 ? 131 : 111));
        const unsigned expected = width == 32  ? 42u
                                  : width == 4 ? 0x7f8081feu
                                  : width == 2 ? 0x7f80u
                                               : 0xffffff80u;
        CHECK(c.r[0] == expected);
        if (width == 32)
            CHECK(std::memcmp(c.fr, m.ram() + 0x1020, 32) == 0);
        CHECK(std::memcmp(m.ram() + 0x1000, m.ram() + 0x2000, 2 * width) == 0);
    }
    for (auto op : {Op::Set1, Op::Set2, Op::Set4, Op::Set8, Op::Set32}) {
        const auto width = op == Op::Set32 ? 32u : 1u << (static_cast<unsigned>(op) - 4);
        auto c = setup(2);
        c.r[5] = 0xff81ab02u;
        std::memset(m.ram() + 0x2000, 0, 65);
        REQUIRE(try_bulk(c, m, op));
        for (unsigned i = 0; i < 2 * width; ++i) {
            const auto shift = i % (width < 4 ? width : 4) * 8;
            CHECK(m.read8(dst + i) == ((c.r[5] >> shift) & 255u));
        }
        CHECK(m.read8(dst + 2 * width) == 0);
        CHECK(c.r[4] == dst + 2 * width + (width == 32 ? 32 : 0));
        CHECK(c.cycles == (width == 32 ? 124 : width == 8 ? 111 : 108));
        if (width == 32)
            CHECK(c.r[1] == dst + 64);
        if (width >= 8) {
            CHECK(c.fpul == c.r[5]);
            CHECK(std::memcmp(&c.fr[0], &c.r[5], 4) == 0);
            CHECK(std::memcmp(&c.fr[1], &c.r[5], 4) == 0);
        }
    }
}

TEST_CASE("system memory falls back before committing any register or RAM write") {
    DcMemory m;
    m.write32(dst, 17);
    m.write32(sp - 4, 23);
    auto c = setup(4);
    auto op = Op::Copy4;
    SUBCASE("RAM mirror") {
        c.r[5] = 0x8d002004;
    }
    SUBCASE("source crosses mirror") {
        c.r[5] = 0x8cfffff8;
    }
    SUBCASE("SHC spill aliases destination") {
        op = Op::Memcpy;
        c.r[15] = 0x8d002004;
    }
    SUBCASE("unaligned") {
        ++c.r[4];
    }
    SUBCASE("event on last cycle") {
        c.next_event = 119;
    }
    SUBCASE("event in loop") {
        c.next_event = 107;
    }
    SUBCASE("wraparound count") {
        c.r[6] = 0x40000001;
    }
    SUBCASE("zero DT loop") {
        c.r[6] = 0;
    }
    SUBCASE("device bus") {
        c.r[5] = 0xa4000000;
    }
    SUBCASE("store queue") {
        c.r[4] = 0xe0000000;
    }
    SUBCASE("tracing writes") {
        m.hash_writes = true;
    }
    SUBCASE("journaling") {
        m.journaling = true;
    }
    SUBCASE("instrumented stores") {
        m.disable_fast_writes();
    }
    SUBCASE("unpaired transfer") {
        op = Op::Copy32;
        c.fpscr = dream::sh4::FPSCR_SZ;
    }
    const auto before = c;
    CHECK_FALSE(try_bulk(c, m, op));
    CHECK(std::memcmp(&before, &c, sizeof(c)) == 0);
    CHECK(m.read32(dst) == 17);
    CHECK(m.read32(sp - 4) == 23);
}

TEST_CASE("SHC small jump, large speculative tail, byte loop and stack stores") {
    DcMemory m;
    for (unsigned i = 0; i < 20; ++i) m.write32(src + 4 * i, 0x80000081u + i);
    constexpr auto table = 0x8c000800u;
    for (unsigned n : {4u, 64u, 68u, 72u}) {
        auto c = setup(0);
        c.r[0] = n;
        c.r[1] = dst;
        c.r[2] = src;
        c.r[3] = 91;
        if (n <= 64) {
            CHECK_FALSE(try_bulk(c, m, Op::QuickMvn, table));
            m.write32(table + n, table - 6 - n);
        }
        REQUIRE(try_bulk(c, m, Op::QuickMvn, table));
        CHECK(c.r[0] == m.read32(src + (n <= 64 ? 0 : n)));
        CHECK(c.r[1] == dst + (n <= 64 ? 0 : n & ~7u));
        CHECK(c.t == (n <= 64));
        CHECK(m.read32(sp - 4) == 91);
        CHECK(c.cycles == (n <= 64 ? 113 + n / 4 * 3 : n == 68 ? 190 : 195));
        CHECK(std::memcmp(m.ram() + 0x1000, m.ram() + 0x2000, n) == 0);
    }
    auto c = setup(0);
    c.r[0] = 5;
    c.r[1] = dst;
    c.r[2] = src;
    REQUIRE(try_bulk(c, m, Op::SlowMvn));
    CHECK(c.r[0] == 0xffffff82u);
    CHECK(c.r[1] == dst + 4);
    CHECK(c.cycles == 132);
    CHECK(m.read32(sp - 4) == src);
    CHECK(m.read32(sp - 12) == c.r[4]);
}

TEST_CASE("SHC byte and string primitives preserve signed loads and use unsigned comparison") {
    DcMemory m;
    m.write32(src, 0x00558011);
    auto c = setup(8);
    c.r[4] = src;
    REQUIRE(try_bulk(c, m, Op::Strlen));
    CHECK(c.r[0] == 3);
    CHECK(c.r[4] == src + 4);
    CHECK(c.cycles == 127);
    c = setup(8);
    c.r[5] = 0xfeed;
    REQUIRE(try_bulk(c, m, Op::Memset));
    CHECK(m.read32(dst + 4) == 0xededededu);
    CHECK(c.cycles == 137);
    c = setup(8);
    REQUIRE(try_bulk(c, m, Op::Strncpy));
    CHECK(m.read32(dst) == 0x00558011);
    CHECK(m.read32(dst + 4) == 0);
    CHECK(c.cycles == 163);
    c = setup(8);
    REQUIRE(try_bulk(c, m, Op::Strncmp));
    CHECK(c.r[0] == 0);
    CHECK(c.r[5] == 3);
    CHECK(c.cycles == 168);
    m.write8(dst + 1, 0x11);
    c = setup(8);
    REQUIRE(try_bulk(c, m, Op::Strncmp));
    CHECK(c.r[0] == 0x11u - 0x80u);
    CHECK(c.r[2] == 0xffffff80u);
    CHECK(c.r[3] == 0x80u);
    CHECK(c.cycles == 135);
}

TEST_CASE("system timer leaves are unsigned guest arithmetic with independent module controls") {
    DcMemory m;
    auto c = setup(4);
    c.r[4] = 0xfffffffe;
    c.r[5] = 3;
    REQUIRE(try_bulk(c, m, Op::DiffCount));
    CHECK(c.r[0] == 5);
    CHECK(c.cycles == 104);
    c.r[4] = 0xffffffff;
    REQUIRE(try_bulk(c, m, Op::MicroToCount));
    CHECK(c.r[0] == (0xffffffffull * 100 / 128));
    CHECK(c.r[2] == c.macl);
    CHECK(c.r[3] == 0xfffffff9);
    CHECK(c.cycles == 120);
    for (auto module : {sdk::Module::SyMemory, sdk::Module::Shc, sdk::Module::Timer}) {
        sdk::set_enabled(module, false);
        c = setup(4);
        CHECK(try_bulk(c, m, Op::Copy1) == (module != sdk::Module::SyMemory));
        c = setup(4);
        CHECK(try_bulk(c, m, Op::Memcpy) == (module != sdk::Module::Shc));
        c = setup(4);
        CHECK(try_bulk(c, m, Op::DiffCount) == (module != sdk::Module::Timer));
        sdk::set_enabled(module, true);
    }
}

#ifdef DREAM_NETPLAY
TEST_CASE("reverse SHC copy captures stack first and destination blocks in guest order") {
    using dream::mem::Bank;
    using dream::mem::WriteWatch;
    DcMemory m;
    struct Watch final : WriteWatch {
        unsigned count = 0;
        std::array<unsigned, 8> indices{};
        std::array<unsigned, 8> original{};
        std::array<std::uint64_t, 2> bits{};
        void capture(Bank bank, unsigned index) override {
            indices.at(count) = index;
            original.at(count++) = ranges[static_cast<unsigned>(bank)].base[index * block];
        }
    } watch;
    watch.ranges[0] = {m.ram(), 0x4000, watch.bits.data()};
    std::memset(m.ram() + 0x2000, 0x5a, 768);
    std::memset(m.ram() + 0x1000, 0x7b, 768);
    auto c = setup(768);
    const auto previous = WriteWatch::current();
    WriteWatch::active = &watch;
    const bool copied = try_bulk(c, m, Op::Memcpy);
    WriteWatch::active = previous;
    REQUIRE(copied);
    REQUIRE(watch.count == 4);
    CHECK(watch.indices[0] == (sp - 4 - 0x8c000000) / WriteWatch::block);
    for (unsigned i = 1; i < watch.count; ++i) {
        CHECK(watch.indices[i] == 0x2000 / WriteWatch::block + 3 - i);
        CHECK(watch.original[i] == 0x5a);
    }
    CHECK(m.read32(dst) == 0x7b7b7b7bu);
    CHECK(c.r[5] == dst);
    CHECK(c.r[7] == src);
}
#endif

}  // namespace
