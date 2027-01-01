#include "dream/runtime/checkpoint.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/deferred_rte.h"
#include "dream/runtime/sh4/dispatch.h"
#include "dream/runtime/system.h"

#include "doctest.h"
#include "game/hooks/runtime.h"
#include "game/patches/registry.h"

namespace dream::mslug6::patches {
namespace {

constexpr std::uint32_t idle = 0x8c01c64eu, resume = 0x8c01c416u, stack = 0x8c008000u;

void yield_to_self(sh4::Ctx& c, Memory& m) {
    c.pc = 0x8c037950u;
    c.pr = c.spc = resume;
    c.r[15] = stack;
    if (!sh4::rte(c, m)) {
        c.r[8] = 1;  // Ordinary dispatch.
        sh4::nonlocal_return(c, m, c.pc);
    }
}

void finish(sh4::Ctx& c, Memory&) {
    c.r[9] = 1;
    c.pr = 0;
}

TEST_CASE("loading optimization: same-task returns survive the warning and restore") {
    const sh4::FunctionEntry entries[] = {{idle, yield_to_self, nullptr, 0, idle + 2},
                                          {resume, finish, nullptr, 0, resume + 2}};
    sh4::register_functions(entries, 2);
    System sys;
    sys.install();
    sys.memory.write32(stack + 4, 0x8c01c4e0u);
    sys.memory.write32(stack + 20, idle);
    const auto check = [&](bool fast) {
        auto& c = sys.ctx;
        c = {};
        c.r[15] = stack + 24;
        c.gbr = 0x8c364aa0u;
        c.next_event = 100;
        sh4::run_guest(c, sys.memory,
                       [](sh4::Ctx& cpu, Memory& m) { sh4::nonlocal_return(cpu, m, idle); });
        CHECK(c.r[8] == (fast ? 0u : 1u));
        CHECK(c.r[9] == 1);
        CHECK(c.cycles == 0);
    };

    auto patch = make_loading_optimization_patch();
    const boot::PatchOptions accurate{"mslug6", true, true};
    REQUIRE(patch->configure(1, accurate));
    patch->on_machine_ready(sys, nullptr);
    patch->on_guest_vblank(sys);
    check(true);
    set_warning_countdown(true);
    check(true);
    set_warning_countdown(false);
    check(true);

    Checkpoint state;
    sh4::capture_dispatch(state);
    const auto offset = state.image()->size();
    patch->capture(state);
    REQUIRE(state.image()->size() == offset + 2);
    CHECK(state.image()->at(offset) == 2);
    CHECK(state.image()->at(offset + 1) == 0);
    sh4::set_deferred_rte({});
    check(false);
    state.restore();
    check(true);
    patch->on_run_stopped(sys);
    check(false);

    CHECK_FALSE(patch->configure(0, accurate));
    patch->on_machine_ready(sys, nullptr);
    patch->on_guest_vblank(sys);
    set_warning_countdown(true);
    check(false);
}

}  // namespace
}  // namespace dream::mslug6::patches
