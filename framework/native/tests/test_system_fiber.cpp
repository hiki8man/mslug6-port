#include <array>
#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/mem/write_watch.h"
#include "dream/runtime/sh4/ops.h"

#include "doctest.h"
#include "native/sdk.h"
#include "native/system/fiber.h"

namespace {

using namespace dream;
using namespace dream::native::system;
constexpr std::uint32_t kFrame = 0xac001004u;

sh4::Ctx entry(mem::DcMemory& m, std::uint32_t fpscr) {
    sh4::Ctx c{};
    c.gbr = kFrame;
    c.r[0] = kFrame + 128;
    m.write32(kFrame, c.r[0]);
    m.write32(kFrame + 4, kFrame + 384);
    m.write32(kFrame + 20, 1234);
    for (unsigned i = 0; i < 16; ++i) {
        if (i)
            c.r[i] = 100 + i;
        if (i < 8)
            c.r_bank[i] = 200 + i;
        const unsigned a = 0x7f800001u + i, b = 0x80000000u + i;
        std::memcpy(c.fr + i, &a, 4);
        std::memcpy(c.xf + i, &b, 4);
    }
    c.pc = 1;
    c.pr = 2;
    c.ssr = 3;
    c.spc = 4;
    c.mach = 5;
    c.macl = 6;
    c.fpul = 7;
    c.fpscr = fpscr;
    c.t = 1;
    c.sr = 0x70008000u;
    c.cycles = 800;
    c.next_event = 1200;
    return c;
}

TEST_CASE("syFbr preserves both physical FP banks and every register across a task switch") {
    mem::DcMemory m;
    for (unsigned bits = 0; bits < 16; ++bits) {
        CAPTURE(bits);
        const unsigned mode = (bits << 18) | (bits & 1);
        const auto initial = entry(m, mode);
        auto c = initial;
        REQUIRE(try_save_fiber(c, m));
        CHECK(c.cycles == initial.cycles + 114);
        CHECK(c.r[0] == kFrame + 128);
        CHECK(c.r[1] == sh4::FPSCR_FR);
        CHECK(c.r[2] == ((mode & ~sh4::FPSCR_SZ) | sh4::FPSCR_FR));
        CHECK(c.fpscr == c.r[2]);
        CHECK(c.t == initial.t);
        CHECK(c.sr == initial.sr);
        const bool f = (mode & sh4::FPSCR_FR) != 0;
        CHECK(std::memcmp(c.fr, f ? initial.fr : initial.xf, 64) == 0);
        CHECK(std::memcmp(c.xf, f ? initial.xf : initial.fr, 64) == 0);
        const auto* image = m.ram() + 0x1084;
        CHECK(std::memcmp(image, c.fr, 64) == 0);
        CHECK(std::memcmp(image + 64, c.xf, 64) == 0);
        CHECK(std::memcmp(image + 128, initial.r_bank, 32) == 0);
        CHECK(m.read32(kFrame + 288) == 1234);
        CHECK(std::memcmp(image + 164, initial.r + 1, 60) == 0);
        const unsigned last[] = {3, 4, kFrame, 5, 6, 2, mode, 7};
        CHECK(std::memcmp(image + 224, last, sizeof(last)) == 0);

        // The new context's GBR need not be the frame used to read it.
        m.write32(kFrame + 360, kFrame + 1024);
        m.write32(kFrame + 288, 0xffffffff);
        sh4::Ctx incoming{};
        incoming.gbr = kFrame;
        incoming.r[0] = kFrame + 128;
        incoming.pc = 0x345;
        incoming.cycles = 11;
        incoming.next_event = 105;
        incoming.fpscr = mode ^ sh4::FPSCR_FR;
        auto expected = initial;
        expected.gbr += 1024;
        expected.r[0] = kFrame + 384;
        expected.pc = incoming.pc;
        expected.cycles = 104;
        expected.next_event = incoming.next_event;
        expected.t = expected.sr = 0;
        REQUIRE(try_restore_fiber(incoming, m));
        CHECK(std::memcmp(&expected, &incoming, sizeof(incoming)) == 0);
    }
    sh4::Ctx reset{};
    sh4::write_fpscr(reset, 0);
}

TEST_CASE("syFbr refuses events, observers and invalid images without partial state") {
    mem::DcMemory m;
    auto c = entry(m, 0);
    auto reject = [&](sh4::Ctx in) {
        const auto before = in;
        CHECK_FALSE(try_save_fiber(in, m));
        CHECK_FALSE(try_restore_fiber(in, m));
        CHECK(std::memcmp(&before, &in, sizeof(in)) == 0);
        CHECK(m.read32(kFrame + 288) == 0);
    };
    native::sdk::set_enabled(native::sdk::Module::Fiber, false);
    reject(c);
    native::sdk::set_enabled(native::sdk::Module::Fiber, true);
    m.journaling = true;
    reject(c);
    m.journaling = false;
    m.hash_writes = true;
    reject(c);
    CHECK(m.writes_hashed == 0);
    m.hash_writes = false;
    m.watch_lo = 0x0c000000;
    m.watch_hi = 0x0d000000;
    m.on_watch_write = [](std::uint32_t, std::uint32_t, unsigned) { FAIL("unexpected write"); };
    reject(c);
    m.on_watch_write = {};
    m.write32(kFrame + 4, kFrame + 388);
    CHECK_FALSE(try_save_fiber(c, m));
    m.write32(kFrame + 4, kFrame + 384);
    auto bad = c;
    bad.r[0] += 4;
    reject(bad);
    bad = c;
    bad.gbr = 0x8cfffff0;
    bad.r[0] = bad.gbr + 128;
    reject(bad);
    c.next_event = c.cycles + 114;
    CHECK_FALSE(try_save_fiber(c, m));
    c.next_event = c.cycles + 93;
    reject(c);
    CHECK(m.faults().total() == 0);
}

#if defined(DREAM_NETPLAY) && !defined(AW_AOT_CLIENT)
TEST_CASE("syFbr captures original RAM across rollback block boundaries") {
    using mem::WriteWatch;
    struct Log : WriteWatch {
        std::array<std::uint8_t, 512> saved{};
        unsigned n = 0;
        void capture(mem::Bank bank, unsigned index) override {
            if (bank == mem::Bank::Ram && index == 16 + n && n < 2) {
                std::memcpy(saved.data() + n * block, ranges[0].base + index * block, block);
                ++n;
            }
        }
    } log;
    mem::DcMemory m;
    auto c = entry(m, 0);
    std::uint64_t seen = 0;
    log.ranges[0] = {m.ram(), 64 * WriteWatch::block, &seen};
    std::array<std::uint8_t, 512> before{};
    std::memcpy(before.data(), m.ram() + 4096, before.size());
    auto* previous = WriteWatch::active;
    WriteWatch::active = &log;
    const bool hit = try_save_fiber(c, m);
    WriteWatch::active = previous;
    REQUIRE(hit);
    CHECK(log.n == 2);
    CHECK(log.saved == before);
}
#endif

}  // namespace
