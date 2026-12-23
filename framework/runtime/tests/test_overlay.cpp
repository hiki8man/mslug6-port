#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/dispatch.h"
#include "dream/runtime/system.h"

#include "doctest.h"

using namespace dream;

namespace {
int hits_a = 0, hits_b = 0;
void fa(sh4::Ctx&, Memory&) {
    ++hits_a;
}
void fb(sh4::Ctx&, Memory&) {
    ++hits_b;
}
const std::uint16_t sig_a[] = {0x6206, 0xD002};
const std::uint16_t sig_b[] = {0x64F6, 0x60F6};
const sh4::FunctionEntry overlay_table[] = {{0x8C0F0000u, &fa, sig_a, 2},
                                            {0x8C0F0000u, &fb, sig_b, 2}};
}  // namespace

TEST_CASE("overlay: one address dispatches to the translation whose code is in RAM") {
    System sys;
    sys.install();
    sh4::register_functions(overlay_table, 2);
    auto& m = sys.memory;
    m.write16(0x8C0F0000u, 0x6206);
    m.write16(0x8C0F0002u, 0xD002);
    sh4::call_indirect(sys.ctx, m, 0x8C0F0000u);
    CHECK(hits_a == 1);
    CHECK(hits_b == 0);
    m.write16(0x8C0F0000u, 0x64F6);
    m.write16(0x8C0F0002u, 0x60F6);
    sh4::call_indirect(sys.ctx, m, 0xAC0F0000u);  // any RAM alias
    CHECK(hits_a == 1);
    CHECK(hits_b == 1);
    CHECK(sh4::find_function(0x8C0F0000u) == nullptr);  // no memory to check against
    // Neither translation matches: the address is untranslated for the miss handler.
    m.write16(0x8C0F0000u, 0x000B);  // rts
    m.write16(0x8C0F0002u, 0x0009);  // nop
    sys.ctx.pr = 0x8C0F0100u;
#ifdef DREAM_DEV_INTERPRETER
    sh4::call_indirect(sys.ctx, m, 0x8C0F0000u);
#else
    CHECK_THROWS_AS(sh4::call_indirect(sys.ctx, m, 0x8C0F0000u), UntranslatedCall);
#endif
    CHECK(hits_a == 1);
    CHECK(hits_b == 1);
    CHECK(sys.untranslated.total() == 1);
}

TEST_CASE("dispatch: only a unique continuation overrides an overlapping range") {
    constexpr std::uint32_t entry = 0x8C0F5000u;
    const auto outer = [](sh4::Ctx& c, Memory&, std::uint32_t) { c.r[0] = 1; };
    const auto inner = [](sh4::Ctx& c, Memory&, std::uint32_t) { c.r[0] = 2; };
    const sh4::FunctionEntry table[] = {{entry, fa, nullptr, 0, entry + 32, outer},
                                        {entry + 4, fb, nullptr, 0, entry + 24, inner}};
    sh4::register_functions(table, 2);
    const sh4::ResumeRoute routes[] = {
        {entry + 8, entry}, {entry + 10, entry}, {entry + 10, entry + 4}};
    sh4::register_resume_routes(routes, 3);
    System sys;
    sys.install();
    sh4::resume_at(sys.ctx, sys.memory, entry + 8);
    CHECK(sys.ctx.r[0] == 1);
    sh4::resume_at(sys.ctx, sys.memory, entry + 10);
    CHECK(sys.ctx.r[0] == 2);
    sh4::set_interpret_range(entry, entry + 4);
    sh4::resume_at(sys.ctx, sys.memory, entry + 8);
    sh4::set_interpret_range(0, 0);
    CHECK(sys.ctx.r[0] == 2);
}

#ifdef DREAM_NETPLAY
TEST_CASE("dispatch: a late poll yields once at a verified back-edge outside exception delivery") {
    constexpr std::uint32_t entry = 0x8C0F4000u;
    constexpr std::uint32_t loop = entry + 2;
    const auto run = [](sh4::Ctx& c, Memory& m) {
        sh4::request_dispatch(c, 100, [](std::uint32_t pc, std::uint32_t pr) noexcept {
            return pc == loop && pr == 0;
        });
        c.pc = loop;
        c.cycles = 99;
        sh4::deliver_irq(c, m);  // too soon
        c.cycles = 100;
        c.pr = entry;
        sh4::deliver_irq(c, m);  // another caller
        c.pr = 0;
        auto& sys = static_cast<System&>(*sh4::hooks());
        ++sys.nesting;
        sh4::deliver_irq(c, m);  // inside an interrupt handler
        --sys.nesting;
        c.cycles = 101;
        sh4::deliver_irq(c, m);
        FAIL("expected a dispatch before further guest execution");
    };
    const auto resume = [](sh4::Ctx& c, Memory& m, std::uint32_t) {
        ++c.r[0];
        sh4::deliver_irq(c, m);  // same PC, request has expired
    };
    const sh4::FunctionEntry fn{entry, run, nullptr, 0, loop + 2, resume};
    sh4::register_functions(&fn, 1);
    System sys;
    sys.install();
    unsigned dispatches = 0;
    sh4::run_with_dispatch(sys.ctx, sys.memory, entry, [&](std::uint32_t& pc) {
        ++dispatches;
        REQUIRE(dispatches == 1);
        CHECK(pc == loop);
        CHECK(sys.sched.now() == 101);
        CHECK_FALSE(sys.in_exception_frame());
    });
    CHECK(dispatches == 1);
    CHECK(sys.ctx.r[0] == 1);
}
#endif
