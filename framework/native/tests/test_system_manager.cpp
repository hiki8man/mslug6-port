#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "native/sdk.h"
#include "native/system/manager.h"

namespace {

using namespace dream;
using namespace dream::native::system;
constexpr unsigned table = 0x8c002000, sp = 0xac001008, timer = 0x8c000200;

sh4::Ctx setup() {
    sh4::Ctx c{};
    c.cycles = 11;
    c.next_event = 2000;
    c.pc = 101;
    c.pr = 102;
    c.r[0] = 103;
    c.r[4] = 104;
    c.r[8] = 105;
    c.r[15] = sp;
    c.t = 1;
    return c;
}

TEST_CASE("syMng skips holes only up to an actual callback and rechecks the group on return") {
    mem::DcMemory m;
    for (unsigned g = 0; g < 5; ++g) {
        CAPTURE(g);
        const auto kind = g < 3 ? ScanKind::Task02 : g == 3 ? ScanKind::Task3 : ScanKind::Task4;
        const auto group = table + g * 128;
        const auto step = g < 3 ? 28u : 22u;
        for (unsigned first = 0; first < 16; ++first) {
            CAPTURE(first);
            auto c = setup();
            auto expected = c;
            m.write32(sp, 123);
            m.write32(sp + 4, 0);
            m.write32(sp + 12, g);
            const auto slot = group + first * 8;
            m.write32(slot, timer);
            m.write32(slot + 4, 0x01234567);
            expected.r[1] = g < 3 ? g * 128 : slot;
            expected.r[2] = timer;
            expected.r[3] = g < 3 ? slot : group;
            expected.t = 0;
            expected.cycles += first * step + (g < 3 ? 18 : 12);
            REQUIRE(try_scan_slots(c, m, table, kind) == ScanStep::Callback);
            CHECK(std::memcmp(&expected, &c, sizeof(c)) == 0);
            CHECK(m.read32(sp + 4) == first);
            CHECK(m.read32(sp + 8) == slot);
            CHECK(m.read32(sp) == 123);
            m.write32(slot, 0);
            // Simulate callback side effects on its caller's group and index.
            const auto next = g < 3 ? (g + 1) % 3 : g;
            m.write32(sp + 12, next);
            m.write32(sp + 4, first);
            m.write32(sp, 321);
            expected.r[1] = expected.r[2] = expected.r[3] = 16;
            expected.t = 1;
            expected.cycles += (16 - first) * step - 1;
            REQUIRE(try_scan_slots(c, m, table, kind) == ScanStep::Done);
            CHECK(std::memcmp(&expected, &c, sizeof(c)) == 0);
            CHECK(m.read32(sp) == 321);
            CHECK(m.read32(sp + 4) == 16);
            CHECK(m.read32(sp + 8) == table + next * 128 + 120);
        }
    }
}

TEST_CASE("syMng restores the exact next loop head at a deadline, even before a callback") {
    mem::DcMemory m;
    for (const auto kind : {ScanKind::Task02, ScanKind::Task3, ScanKind::Task4}) {
        CAPTURE(static_cast<int>(kind));
        const bool indexed = kind == ScanKind::Task02;
        const unsigned g = indexed ? 2 : kind == ScanKind::Task3 ? 3 : 4;
        const auto base = table + g * 128;
        const auto step = indexed ? 28u : 22u;
        const auto to_callback = indexed ? 18u : 12u;
        constexpr unsigned first = 2;
        for (unsigned n = 1; n < 16 - first; ++n) {
            CAPTURE(n);
            const unsigned i = first + n;
            const unsigned last = base + 8 * (i - 1);
            for (const bool callback : {false, true}) {
                CAPTURE(callback);
                m.write32(sp, 123);
                m.write32(sp + 4, first);
                m.write32(sp + 8, 42);
                m.write32(sp + 12, g);
                m.write32(last + 8, callback ? timer : 0);
                const auto next = callback ? to_callback : step - (i == 15);
                auto c = setup();
                // At equality the complete next iteration belongs to AOT.
                c.next_event = c.cycles + n * step + next;
                auto expected = c;
                expected.cycles += n * step;
                expected.r[1] = expected.r[2] = i;
                expected.r[3] = 16;
                expected.t = 0;
                REQUIRE(try_scan_slots(c, m, table, kind) == ScanStep::Prefix);
                CHECK(std::memcmp(&expected, &c, sizeof(c)) == 0);
                CHECK(m.read32(sp) == 123);
                CHECK(m.read32(sp + 4) == i);
                CHECK(m.read32(sp + 8) == last);
                CHECK(m.read32(sp + 12) == g);
                CHECK(try_scan_slots(c, m, table, kind) == ScanStep::Fallback);
                CHECK(std::memcmp(&expected, &c, sizeof(c)) == 0);
                ++c.next_event;
                const auto result = try_scan_slots(c, m, table, kind);
                CHECK(result == (callback  ? ScanStep::Callback
                                 : i == 15 ? ScanStep::Done
                                           : ScanStep::Prefix));
                CHECK(c.cycles + 1 == c.next_event);
                CHECK(m.read32(sp + 8) == last + 8);
                m.write32(last + 8, 0);
            }
        }
    }
}

TEST_CASE("syMng yields leave the timer call and the actual task switch to AOT") {
    mem::DcMemory m;
    for (unsigned task = 1; task <= 4; ++task) {
        auto c = setup();
        c.r[4] = task;
        m.write32(table, task == 4 ? task : 0);
        auto expected = c;
        expected.r[1] = timer;
        expected.r[2] = table;
        expected.r[3] = task * 4;
        expected.r[8] = table + 128 + task * 4;
        expected.r[15] -= 12;
        expected.t = 0;
        expected.cycles += 23;
        REQUIRE(try_prepare_yield(c, m, table, table + 128, timer));
        CHECK(std::memcmp(&expected, &c, sizeof(c)) == 0);
        CHECK(m.read32(sp - 4) == 105);
        CHECK(m.read32(sp - 8) == c.pr);
        CHECK(m.read32(sp - 12) == task);
        CHECK(m.read32(table) == task);
    }
}

TEST_CASE("syMng rejects event edges and mirrored aliases before writing any stack words") {
    mem::DcMemory m;
    auto c = setup();
    c.r[4] = 1;
    auto reject = [&](sh4::Ctx in, unsigned base) {
        const auto before = in;
        CHECK(try_scan_slots(in, m, base, ScanKind::Task02) == ScanStep::Fallback);
        CHECK_FALSE(try_prepare_yield(in, m, base, table, timer));
        CHECK(std::memcmp(&before, &in, sizeof(in)) == 0);
        CHECK(m.read32(sp - 8) == 0);
        CHECK(m.read32(sp + 8) == 0);
    };
    native::sdk::set_enabled(native::sdk::Module::Manager, false);
    reject(c, table);
    native::sdk::set_enabled(native::sdk::Module::Manager, true);
    reject(c, 0x8c001000);
    m.hash_writes = true;
    reject(c, table);
    CHECK(m.writes_hashed == 0);
    m.hash_writes = false;
    m.watch_lo = 0x0c000000;
    m.watch_hi = 0x0d000000;
    m.on_watch_write = [](std::uint32_t, std::uint32_t, unsigned) { FAIL("unexpected write"); };
    reject(c, table);
    m.on_watch_write = {};
    c.next_event = c.cycles + 23;
    reject(c, table);
    c.next_event = c.cycles + 28;
    CHECK(try_scan_slots(c, m, table, ScanKind::Task02) == ScanStep::Fallback);
    c.r[4] = 0;
    m.write32(sp + 4, 16);
    reject(c, table);
    m.write32(sp + 4, 0);
    m.write32(sp + 12, 3);
    c.r[4] = 5;
    reject(c, table);
}

}  // namespace
