#include "dream/runtime/checkpoint.h"
#include "dream/runtime/sh4/deferred_rte.h"
#include "dream/runtime/sh4/dispatch.h"
#include "dream/runtime/system.h"

#include "doctest.h"
#include "native/helpers.h"
#include "native/system/return_path.h"

namespace {
using namespace dream;
using namespace dream::native::system;

constexpr ReturnPath path{0x8c004100, 0x8c004200, 0x8c004300, 0x8c004400};
constexpr std::uint32_t stack = 0x8c008000;

// Synthetic translated calls. R0-R3 supply the tuple restored by the task
// switch. R8 counts host throws, R9 counts resumed guest continuations.
void restore(sh4::Ctx& c, Memory& m) {
    c.pc = c.r[0];
    c.pr = c.r[1];
    c.gbr = c.r[2];
    c.r[15] = c.r[3];
    if (!sh4::rte(c, m)) {
        ++c.r[8];
        sh4::nonlocal_return(c, m, c.pc);
    }
    if (sh4::deferred_rte_pending(c))
        return;
    c.pr = 0;  // RTE in an exception handler returns to its delivery site.
}

void resume(sh4::Ctx& c, Memory& m) {
    if (c.cycles >= c.next_event)
        sh4::deliver_irq(c, m);
    ++c.r[9];
    c.pr = 0;
}

struct Fixture {
    System sys;
    ReturnCounts counts{};

    Fixture() {
        static const bool registered = [] {
            const sh4::FunctionEntry entries[] = {
                {path.entry_pc, restore, nullptr, 0, path.entry_pc + 2},
                {path.yield_resume, resume, nullptr, 0, path.yield_resume + 2}};
            sh4::register_functions(entries, 2);
            return true;
        }();
        (void)registered;
        sys.install();
    }
    ~Fixture() {
        unregister_return_path();
        native::set_enabled(true);
    }

    sh4::Ctx& prepare() {
        auto& c = sys.ctx;
        c = {};
        c.r[0] = path.rte_pc;
        c.r[1] = c.spc = path.yield_resume;
        c.r[2] = c.gbr = 0x8c005000;
        c.r[3] = stack;
        c.r[15] = stack + 24;
        c.ssr = sh4::SR_T;
        c.cycles = 100;
        c.next_event = 101;
        sys.memory.write32(stack + 4, path.caller_resume);
        sys.memory.write32(stack + 20, path.entry_pc);
        return c;
    }

    void run() {
        sh4::run_guest(sys.ctx, sys.memory,
                       [](sh4::Ctx& c, Memory& m) { sh4::nonlocal_return(c, m, path.entry_pc); });
        CHECK_FALSE(sh4::deferred_rte_pending(sys.ctx));
        CHECK(sys.ctx.cycles == 100);
        CHECK(sys.ctx.t == 1);
    }
};

TEST_CASE("syMng same-task RTE preserves the poll at the resumed PC") {
    Fixture f;
    auto& c = f.prepare();
    REQUIRE(register_return_path(path, &f.counts));
    const auto event = f.sys.sched.add("return", [&](std::uint64_t now, std::uint64_t late) {
        CHECK(now == 100);
        CHECK(late == 0);
        CHECK(c.pc == path.yield_resume);
        CHECK(c.r[9] == 0);
    });
    f.sys.sched.request(event, 100);
    c.next_event = c.cycles;
    f.run();
    CHECK_FALSE(f.sys.sched.armed(event));
    CHECK(c.r[8] == 0);
    CHECK(c.r[9] == 1);
    CHECK(f.counts.hits() == 1);
    CHECK(f.counts.attempts() == 1);

    f.prepare();
    f.sys.nesting = 1;
    f.run();
    CHECK(c.r[8] == 0);
    CHECK(c.r[9] == 0);
    CHECK(f.counts.attempts() == 1);
}

TEST_CASE("syMng RTE rejects a changed task, a damaged frame and a non-RAM stack") {
    Fixture f;
    REQUIRE(register_return_path(path, &f.counts));
    auto reject = [&](ReturnFallback reason) {
        const auto index = static_cast<std::size_t>(reason);
        const auto before = f.counts.values[index];
        f.run();
        CHECK(f.sys.ctx.r[8] == 1);
        CHECK(f.sys.ctx.r[9] == 1);
        CHECK(f.counts.values[index] == before + 1);
    };
    f.prepare().r[0] += 2;
    reject(ReturnFallback::Continuation);
    f.prepare().r[1] += 2;
    reject(ReturnFallback::Continuation);
    f.prepare().spc ^= 0x20000000;  // alias of the same code, different SPC
    reject(ReturnFallback::Continuation);
    f.prepare().r[2] += 4;
    reject(ReturnFallback::Context);
    f.prepare().r[15] += 4;
    reject(ReturnFallback::Stack);
    for (auto sp : {0xa05f8000u, stack + 2, 0x8cfffff0u, 0xfffffff0u}) {
        auto& c = f.prepare();
        c.r[3] = sp;
        c.r[15] = sp + 24;
        reject(ReturnFallback::Stack);
    }
    for (auto offset : {4u, 20u}) {
        f.prepare();
        f.sys.memory.write32(stack + offset, 0);
        reject(ReturnFallback::SavedReturn);
    }
    f.prepare();
    native::set_enabled(false);
    reject(ReturnFallback::Disabled);
    CHECK(f.counts.hits() == 0);
}

TEST_CASE("syMng RTE bindings require explicit registration after a restore") {
    Fixture f;
    auto& c = f.prepare();
    REQUIRE(register_return_path(path, &f.counts));
    Checkpoint slot;
    sh4::capture_dispatch(slot);
    slot.restore();
    f.run();
    CHECK(c.r[8] == 1);
    CHECK(f.counts.attempts() == 0);
    REQUIRE(register_return_path(path));
    f.prepare();
    f.run();
    CHECK(c.r[8] == 0);
    auto invalid = path;
    ++invalid.caller_resume;
    CHECK_FALSE(register_return_path(invalid));
    f.prepare();
    f.run();
    CHECK(c.r[8] == 1);
    REQUIRE(register_return_path(path));
    unregister_return_path();
    f.prepare();
    f.run();
    CHECK(c.r[8] == 1);
}

TEST_CASE("syMng restore rebinds on the current thread without changing checkpoint bytes") {
    Fixture f;
    Checkpoint slot;
    sh4::capture_dispatch(slot);
    const auto bytes = slot.image()->size();
    rebind_on_restore(slot, path, &f.counts);
    CHECK(slot.image()->size() == bytes);
    for (unsigned pass = 1; pass <= 2; ++pass) {
        unregister_return_path();
        slot.restore();
        auto& c = f.prepare();
        f.run();
        CHECK(c.r[8] == 0);
        CHECK(f.counts.hits() == pass);
    }
}
}  // namespace
