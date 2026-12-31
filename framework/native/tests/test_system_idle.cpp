#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/sh4/deferred_rte.h"
#include "dream/runtime/sh4/dispatch.h"
#include "dream/runtime/sh4/dispatch_slice.h"
#include "dream/runtime/sh4/ops.h"
#include "dream/runtime/system.h"

#include "doctest.h"
#include "native/helpers.h"
#include "native/system/idle.h"

namespace {
using namespace dream;
using namespace dream::native::system;

constexpr std::uint32_t entry = 0x8c004600, resume = 0x8c004700;
constexpr std::uint32_t g = 0x8c010020, handle = 0x8c018000, queue = 0xe0010060;
constexpr std::uint32_t table = 0x8c020100;

void start_idle(sh4::Ctx& c, Memory& m) {
    c.pr = entry;
    sh4::nonlocal_return(c, m, entry);
}
void fallback_idle(sh4::Ctx& c, Memory&) {
    c.r[14] = 1;
    c.pr = 0;
}
void finish_idle(sh4::Ctx& c, Memory& m) {
    if (c.cycles >= c.next_event)
        sh4::deliver_irq(c, m);
    c.pr = 0;
}

struct IdleFixture {
    System sys;
    sh4::Ctx& c = sys.ctx;
    mem::DcMemory& m = sys.memory;
    IdleCounts counts;
    ReturnPath path{entry, 0x8c004a00, resume, 0x8c004800};
    IdlePath idle{table, 0x8c030000, 0x8c030100, 0x8c030200, 0x8c030300, 0x8c030400, 2, &counts};

    IdleFixture() {
        sys.install();
        c.pr = entry;
        c.r[15] = g - 12;
        c.gbr = g;
        c.sr = sh4::SR_MD | sh4::SR_RB | 0x20;
        c.fpscr = sh4::FPSCR_FR | sh4::FPSCR_SZ;
        c.cycles = 100;
        c.next_event = 1977;
        c.r[8] = 0x32145678;
        m.set_qacr(0, 12);
        m.set_qacr(1, 12);
        for (unsigned i = 0; i < 16; ++i) {
            c.fr[i] = sh4::u2f(0x41000000 + i);
            c.xf[i] = sh4::u2f(0x42000000 + i);
            m.sq_write32(queue + i * 4, 0x1000 + i);
            m.write32(table + 512 + i * 8 + 4, 0x7777);
        }
        m.write32(idle.task_handles + 16, handle);
        m.write32(handle, g);
        m.write32(idle.current_task, 4);
        m.write32(g - 8, 4);
        m.write32(g, g + 128);
        m.write32(g + 4, g + 384);
        m.write32(g + 8, queue);
        m.write32(g + 12, g + 64);
        sys.tmu.write(sh4::Tmu::kBase + 4, 1, 1);
    }

    ~IdleFixture() {
        unregister_return_path();
        native::set_enabled(true);
        sh4::set_idle_skip(false);
    }

    bool run(std::uint32_t stop = 0, bool observed = false) {
        return try_idle_dispatch(path, idle, c, m, stop, observed);
    }
};

TEST_CASE("syMng only uses a two-cycle dereference with native helpers enabled") {
    IdleFixture f;
    const auto saved = f.c;
    native::sdk::set_enabled(native::sdk::Module::Helpers, false);
    CHECK_FALSE(f.run());
    CHECK(f.counts.rounds == 0);
    CHECK(f.c.cycles == saved.cycles);
    CHECK(f.c.pr == saved.pr);
    f.idle.deref_cycles = 3;
    CHECK(f.run());
    native::sdk::set_enabled(native::sdk::Module::Helpers, true);
}

TEST_CASE("syMng batches only whole empty dispatches before the next deadline") {
    IdleFixture f;
    auto& c = f.c;
    auto& m = f.m;
    REQUIRE(f.run());
    CHECK(f.counts.batches == 1);
    CHECK(f.counts.rounds == 2);
    CHECK(f.counts.cycles == 931 + 945);
    CHECK(c.cycles == 1976);
    CHECK(c.next_event == 0);
    CHECK(f.sys.sched.now() == 100 + 945 + 559);
    CHECK(m.read32(table - 44) == ((100 + 945 + 511) >> 4));
    CHECK(m.read32(f.idle.saved_sr) == c.ssr);
    CHECK(m.read32(f.idle.saved_sr + 4) == handle);
    CHECK(m.read32(f.idle.active_handle) == handle);
    CHECK(c.sr == (sh4::SR_MD | sh4::SR_RB | 0x20));
    CHECK(c.t == 0);
    CHECK(c.pc == resume);
    CHECK(c.pr == resume);
    CHECK(c.r[15] == g - 36);
    CHECK(m.read32(g - 32) == f.path.caller_resume);
    CHECK(m.read32(g - 28) == 0x32145678);
    CHECK(m.read32(g - 20) == 2);
    CHECK(m.read32(g - 16) == entry);
    CHECK(m.read32(g + 20) == f.idle.task_handles);
    for (unsigned i = 0; i < 16; ++i) {
        CHECK(m.read32(g + 64 + i * 4) == 0x1000 + i);
        CHECK(m.read32(g + 128 + i * 4) == 0x41000000 + i);
        CHECK(m.read32(g + 192 + i * 4) == 0x42000000 + i);
        CHECK(m.read32(g + 288 + i * 4) == c.r[i]);
    }
    CHECK(m.read32(g + 352) == c.ssr);
    CHECK(m.read32(g + 356) == resume);
    CHECK(m.read32(g + 376) == c.fpscr);
}

TEST_CASE("syMng rejects every interrupt boundary through the RTE and rechecks the scheduler") {
    IdleFixture f;
    auto& c = f.c;
    for (unsigned cost : {2u, 3u}) {
        f.idle.deref_cycles = cost;
        for (unsigned delta = 0; delta <= 929 + cost; ++delta) {
            c.next_event = c.cycles + delta;
            const auto initial = c;
            REQUIRE_FALSE(f.run());
            REQUIRE(std::memcmp(&initial, &c, sizeof(c)) == 0);
        }
    }
    CHECK(f.counts.rounds == 0);
    CHECK(f.m.read32(g - 16) == 0);
    CHECK(f.sys.sched.now() == 0);
    const int id = f.sys.sched.add("idle", [](std::uint64_t, std::uint64_t) { FAIL("event"); });
    f.sys.sched.request(id, 1032);
    c.next_event = 4000;
    CHECK_FALSE(f.run());
    f.sys.sched.request(id, 1033);
    REQUIRE(f.run());
    CHECK(f.counts.rounds == 1);
    CHECK(c.cycles == 1032);
    CHECK(f.sys.sched.armed(id));
}

TEST_CASE("syMng rejects external work, tracing, invalid maps and ambiguous contexts") {
    IdleFixture f;
    auto& c = f.c;
    auto& m = f.m;
    auto& p = f.idle;
    CHECK_FALSE(f.run(entry));
    CHECK_FALSE(f.run(resume));
    CHECK_FALSE(f.run(f.path.caller_resume));
    for (unsigned i = 0; i < 16; ++i) {
        m.write32(table + 512 + i * 8, 0x41000000);
        CHECK_FALSE(f.run());
        m.write32(table + 512 + i * 8, 0);
    }
    auto reject = [&](std::uint32_t address, std::uint32_t value) {
        auto old = m.read32(address);
        m.write32(address, value);
        CHECK_FALSE(f.run());
        m.write32(address, old);
    };
    reject(table - 4, 1);
    reject(p.current_task, 3);
    reject(p.switch_callback, 0x8c008020);
    reject(p.task_handles + 16, 0xff000000);
    reject(handle, g + 64);
    reject(g + 8, queue + 32);
    reject(g + 12, 0xac010080);
    const auto old = p.active_handle;
    p.active_handle = (g ^ 0x20000000) + 88;
    CHECK_FALSE(f.run());
    p.active_handle = old;
    m.set_qacr(1, 0x10);
    CHECK_FALSE(f.run());
    m.set_qacr(1, 12);
    m.journaling = true;
    CHECK_FALSE(f.run());
    m.journaling = false;
    m.hash_writes = true;
    CHECK_FALSE(f.run());
    m.hash_writes = false;
    f.sys.nesting = 1;
    CHECK_FALSE(f.run());
    f.sys.nesting = 0;
    f.sys.intc.ipra = 0xf000;
    f.sys.intc.set_pending(sh4::Irq::Tmu0, true);
    CHECK_FALSE(f.run());
    f.sys.intc.set_pending(sh4::Irq::Tmu0, false);
    CHECK(f.counts.batches == 0);
    CHECK(c.cycles == 100);
    CHECK(f.sys.sched.now() == 0);
    CHECK(m.read32(g - 16) == 0);
    REQUIRE(f.run(0, true));
    CHECK(f.counts.rounds == 1);
}

TEST_CASE("syMng registration preserves dispatch callbacks, stop PCs and the old idle policy") {
    static const bool once = [] {
        const sh4::FunctionEntry fns[] = {{entry, fallback_idle, nullptr, 0, entry + 2},
                                          {resume, finish_idle, nullptr, 0, resume + 2}};
        sh4::register_functions(fns, 2);
        return true;
    }();
    (void)once;
    IdleFixture f;
    REQUIRE(register_idle_path(f.path, f.idle));
    Checkpoint slot;
    sh4::capture_dispatch(slot);
    rebind_idle_on_restore(slot, f.path, f.idle);
    unregister_return_path();
    slot.restore();
    f.c.pr = 0;
    SUBCASE("unobserved dispatch can batch to the deadline") {
        const int id = f.sys.sched.add("after RTE", [](std::uint64_t, std::uint64_t) {
            FAIL("advanced beyond the resume poll");
        });
        f.sys.sched.request(id, 1977);
        sh4::run_guest(f.c, f.m, start_idle);
        CHECK(f.counts.rounds == 2);
        CHECK(f.sys.sched.now() == 1976);
        CHECK(f.sys.sched.armed(id));
        CHECK(f.c.next_event == 1977);
    }
    SUBCASE("slice sees every resumed continuation by default") {
        unsigned calls = 0;
        sh4::DispatchSlice slice;
        slice.ready = [&] { return ++calls == 1; };
        slice.paused = true;
        slice.pc = entry;
        f.c.pr = entry;
        sh4::run_slice(f.c, f.m, 0, slice);
        CHECK(f.counts.rounds == 1);
        CHECK(calls == 1);
        CHECK(slice.paused);
        CHECK(slice.pc == resume);
    }
    SUBCASE("explicit event-only slice can merge between deadlines") {
        f.idle.merge_dispatch = true;
        REQUIRE(register_idle_path(f.path, f.idle));
        sh4::DispatchSlice slice;
        slice.ready = [] { return true; };
        slice.paused = true;
        slice.pc = entry;
        f.c.pr = entry;
        sh4::run_slice(f.c, f.m, 0, slice);
        CHECK(f.counts.rounds == 2);
        CHECK(slice.paused);
        CHECK(slice.pc == resume);
    }
    SUBCASE("old policy runs the translation") {
        sh4::set_idle_skip(true);
        sh4::run_guest(f.c, f.m, start_idle);
        CHECK(f.counts.attempts == 0);
        CHECK(f.c.r[14] == 1);
    }
    SUBCASE("ordinary register clears the native loop") {
        REQUIRE(register_return_path(f.path));
        sh4::run_guest(f.c, f.m, start_idle);
        CHECK(f.counts.attempts == 0);
        CHECK(f.c.r[14] == 1);
    }
}

#if defined(DREAM_NETPLAY) && !defined(AW_AOT_CLIENT)
TEST_CASE("syMng idle rollback captures stack, SQ, context and control word first touches") {
    struct Log : mem::WriteWatch {
        std::array<std::uint64_t, 16> seen{};
        std::array<unsigned, 12> blocks{};
        std::array<std::array<std::uint8_t, block>, 12> backup{};
        std::size_t count = 0;
        explicit Log(mem::DcMemory& memory) {
            ranges[0] = {memory.ram(), seen.size() * 64 * block, seen.data()};
            active = this;
        }
        ~Log() { active = nullptr; }
        void capture(mem::Bank bank, unsigned index) override {
            REQUIRE(bank == mem::Bank::Ram);
            REQUIRE(count < blocks.size());
            blocks[count] = index;
            std::memcpy(backup[count++].data(), ranges[0].base + block * index, block);
        }
    };
    IdleFixture f;
    const auto base = f.m.ram();
    constexpr auto length = 0x30408u;
    std::vector<std::uint8_t> before(base, base + length);
    {
        Log log(f.m);
        REQUIRE(f.run());
        constexpr unsigned first[] = {0x200, 0x100, 0xff, 0x300, 0x304, 0x101, 0x303};
        REQUIRE(log.count == std::size(first));
        for (std::size_t i = 0; i < log.count; ++i) CHECK(log.blocks[i] == first[i]);
        for (std::size_t i = 0; i < log.count; ++i)
            std::memcpy(base + log.blocks[i] * log.block, log.backup[i].data(), log.block);
    }
    CHECK(std::memcmp(base, before.data(), length) == 0);
    IdleFixture pending;
    pending.sys.request_vblank_dispatch();
    CHECK_FALSE(pending.run());
}
#endif

}  // namespace
