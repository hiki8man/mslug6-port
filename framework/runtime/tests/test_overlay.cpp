#include "dream/runtime/checkpoint.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/dispatch.h"
#ifdef DREAM_NETPLAY
#include "dream/runtime/sh4/dispatch_return.h"
#include "dream/runtime/sh4/dispatch_slice.h"
#include "dream/runtime/sh4/ops.h"
#endif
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
#ifdef DREAM_RUNTIME_INTERPRETER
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
    System sys;
    sys.install();
    sh4::register_functions(table, 1);
    sh4::resume_at(sys.ctx, sys.memory, entry + 8);
    CHECK(sys.ctx.r[0] == 1);
    sh4::register_functions(table + 1, 1);
    sh4::resume_at(sys.ctx, sys.memory, entry + 8);
    CHECK(sys.ctx.r[0] == 2);
    const sh4::ResumeRoute routes[] = {
        {entry + 8, entry}, {entry + 10, entry}, {entry + 10, entry + 4}};
    sh4::register_resume_routes(routes, 3);
    sh4::resume_at(sys.ctx, sys.memory, entry + 8);
    CHECK(sys.ctx.r[0] == 1);
    // Only the original virtual address has a route, even on a cache hit.
    sh4::resume_at(sys.ctx, sys.memory, (entry + 8) | 0x20000000u);
    CHECK(sys.ctx.r[0] == 2);
    sh4::resume_at(sys.ctx, sys.memory, entry + 8);
    CHECK(sys.ctx.r[0] == 1);
    sh4::resume_at(sys.ctx, sys.memory, entry + 10);
    CHECK(sys.ctx.r[0] == 2);
    sh4::set_interpret_range(entry, entry + 4);
    sh4::resume_at(sys.ctx, sys.memory, entry + 8);
    sh4::set_interpret_range(0, 0);
    CHECK(sys.ctx.r[0] == 2);
    sh4::resume_at(sys.ctx, sys.memory, entry + 8);
    CHECK(sys.ctx.r[0] == 1);
    const sh4::ResumeRoute conflict{entry + 8, entry + 4};
    sh4::register_resume_routes(&conflict, 1);
    sh4::resume_at(sys.ctx, sys.memory, entry + 8);
    CHECK(sys.ctx.r[0] == 2);
}

TEST_CASE("dispatch: a failed resume signature cannot cache the enclosing translation") {
    constexpr std::uint32_t entry = 0x8C0F2000u;
    const auto outer = [](sh4::Ctx& c, Memory&, std::uint32_t) { c.r[0] = 1; };
    const auto inner = [](sh4::Ctx& c, Memory&, std::uint32_t) { c.r[0] = 2; };
    const sh4::FunctionEntry table[] = {{entry, fa, nullptr, 0, entry + 32, outer},
                                        {entry + 4, fb, sig_a, 2, entry + 24, inner}};
    sh4::register_functions(table, 2);
    System sys;
    sys.install();
    sys.memory.write16(entry + 4, sig_a[0]);
    sys.memory.write16(entry + 6, 0);
    sh4::resume_at(sys.ctx, sys.memory, entry + 8);
    CHECK(sys.ctx.r[0] == 1);
    sys.memory.write16(entry + 6, sig_a[1]);
    sh4::resume_at(sys.ctx, sys.memory, entry + 8);
    CHECK(sys.ctx.r[0] == 2);
    sys.memory.write16(entry + 6, 0);
    sh4::resume_at(sys.ctx, sys.memory, entry + 8);
    CHECK(sys.ctx.r[0] == 1);
}

#ifdef DREAM_NETPLAY
namespace {
constexpr std::uint32_t chain = 0x8c0f7000u, overlay = chain + 0x20;

void ordinary_leaf(sh4::Ctx& c, Memory&) {
    ++c.r[1];
}

bool exit_leaf(sh4::Ctx& c, Memory&, std::uint32_t pc) {
    CHECK(pc == 0);
    ++c.r[2];
    c.pc = c.pr;
    return true;
}

void other_overlay(sh4::Ctx& c, Memory& m) {
    ++c.r[3];
    sh4::nonlocal_return(c, m, c.pr);
}

bool call_leaf(sh4::Ctx& c, Memory& m, std::uint32_t) {
    if (sh4::dispatch_call(c, m, ordinary_leaf))
        return true;
    FAIL("executed guest code after a direct handoff");
    return false;
}
}  // namespace

TEST_CASE("dispatch: registered calls propagate stop PR and respect the selected overlay") {
    const auto start = [](sh4::Ctx& c, Memory& m) { sh4::nonlocal_return(c, m, chain); };
    const auto plain = [](sh4::Ctx& c, Memory&) { ++c.r[0]; };
    const auto selected = [](sh4::Ctx& c, Memory&) { ++c.r[4]; };
    const auto resume = [](sh4::Ctx& c, Memory&, std::uint32_t) { ++c.r[5]; };
    const auto other = [](sh4::Ctx& c, Memory&, std::uint32_t) { ++c.r[6]; };
    const auto indirect = [](sh4::Ctx& c, Memory& m, std::uint32_t pc) {
        CHECK(pc == 0);
        if (sh4::dispatch_call(c, m, overlay))
            return true;
        FAIL("executed guest code after an indirect handoff");
        return false;
    };
    const sh4::FunctionEntry table[] = {{chain - 4, start},
                                        {chain, plain, nullptr, 0, chain + 2, resume},
                                        {overlay, selected, sig_a, 2, overlay + 4, resume},
                                        {overlay, other_overlay, sig_b, 2},
                                        {chain + 64, plain, nullptr, 0, chain + 68, other}};
    const sh4::DispatchEntry entries[] = {{plain, resume, indirect},
                                          {selected, resume, call_leaf},
                                          {ordinary_leaf, resume, exit_leaf}};
    sh4::register_functions(table, 5);
    sh4::register_dispatch_entries(entries, 3);
    System sys;
    sys.install();
    auto& c = sys.ctx;
    auto& m = sys.memory;
    c.pr = 0x8c0f7100;
    sh4::run_guest(c, m, chain - 4);
    CHECK(c.r[0] == 1);
    unsigned calls = 0;
    const auto hook = [&](std::uint32_t& pc) {
        CHECK(pc == chain);
        ++calls;
    };
    m.write16(overlay, sig_a[0]);
    m.write16(overlay + 2, sig_a[1]);
    sh4::run_with_dispatch(c, m, chain - 4, hook);
    CHECK(calls == 1);
    CHECK(c.r[1] == 0);
    CHECK(c.r[2] == 1);
    CHECK(c.r[4] == 0);
    // Same target, different code. The ordinary function must still unwind.
    m.write16(overlay, sig_b[0]);
    m.write16(overlay + 2, sig_b[1]);
    sh4::run_with_dispatch(c, m, chain - 4, hook);
    CHECK(calls == 2);
    CHECK(c.r[2] == 1);
    CHECK(c.r[3] == 1);
    // A matching plain entry alone cannot identify an interior resume body.
    sh4::run_with_dispatch(c, m, chain - 4, [](std::uint32_t& pc) { pc = chain + 66; });
    CHECK(c.r[5] == 0);
    CHECK(c.r[6] == 1);
}

TEST_CASE("dispatch: IRQ handoff pauses before the handler and RTE preserves another pending IRQ") {
    constexpr std::uint32_t entry = 0x8c0f8000, handler = entry + 0x600;
    const auto start = [](sh4::Ctx& c, Memory& m) { sh4::nonlocal_return(c, m, entry); };
    const auto plain = [](sh4::Ctx& c, Memory&) { ++c.r[10]; };
    const auto resume = [](sh4::Ctx& c, Memory&, std::uint32_t) { ++c.r[11]; };
    const auto trap = [](sh4::Ctx& c, Memory&) { ++c.r[12]; };
    const auto body = [](sh4::Ctx& c, Memory& m, std::uint32_t pc) {
        if (pc) {
            CHECK(pc == entry + 2);
            ++c.r[9];
            return false;
        }
        static_cast<System&>(*sh4::hooks()).request_vblank_dispatch();
        c.pc = entry + 2;
        c.cycles = 37;
        return sh4::dispatch_poll(c, m);
    };
    const auto irq = [](sh4::Ctx& c, Memory& m, std::uint32_t pc) {
        CHECK(pc == 0);
        CHECK(c.spc == entry + 2);
        CHECK(c.cycles == 37);
        ++c.r[8];
        REQUIRE(c.r[8] <= 2);
        if (c.r[8] == 2)
            m.write32(0xa05f6900, 8);
        return sh4::dispatch_rte(c, m);
    };
    const sh4::FunctionEntry table[] = {{entry - 4, start},
                                        {entry, plain, nullptr, 0, entry + 4, resume},
                                        {handler, trap, nullptr, 0, handler + 2, resume}};
    const sh4::DispatchEntry entries[] = {{plain, resume, body}, {trap, resume, irq}};
    sh4::register_functions(table, 3);
    sh4::register_dispatch_entries(entries, 2);
    System sys;
    sys.install();
    auto& c = sys.ctx;
    c.vbr = entry;
    c.r[15] = 0x8c100000u;
    sh4::write_sr(c, sh4::SR_MD);
    c.r[0] = 123;
    sys.memory.write32(0xa05f6930, 8);
    sys.holly.raise(holly::Irq::VBlankIn);
    sh4::DispatchSlice slice{[&] { return sys.take_vblank_dispatch(); }};
    sh4::run_slice(c, sys.memory, entry - 4, slice);
    REQUIRE(slice.paused);
    CHECK(slice.pc == handler);
    CHECK(c.r[8] == 0);
    CHECK(c.sgr == c.r[15]);
    CHECK(c.ssr == sh4::SR_MD);
    CHECK(c.r_bank[0] == 123);
    CHECK(c.next_event == 0);
    CHECK(sys.sched.now() == 37);
    CHECK(sys.nesting == 1);
    sh4::run_slice(c, sys.memory, entry - 4, slice);
    CHECK_FALSE(slice.paused);
    CHECK(sys.interrupts_delivered == 2);
    CHECK(sys.max_nesting == 1);
    CHECK(sys.nesting == 0);
    CHECK(sys.frame_pcs.empty());
    CHECK(sys.frame_sps.empty());
    CHECK(c.r[0] == 123);
    CHECK(c.r[8] == 2);
    CHECK(c.r[9] == 1);
    CHECK(c.r[10] + c.r[11] + c.r[12] == 0);
    CHECK(c.cycles == 37);
    CHECK(c.next_event > c.cycles);
}

TEST_CASE("dispatch: VBlank Out waits for MMIO and yields once at the next poll") {
    constexpr std::uint32_t entry = 0x8C0F4000u;
    constexpr std::uint32_t loop = entry + 2;
    const auto run = [](sh4::Ctx& c, Memory& m) {
        auto& sys = static_cast<System&>(*sh4::hooks());
        c.pc = loop;
        c.cycles = 7;
        sys.advancing_for_device = true;
        sys.request_vblank_dispatch();
        sh4::deliver_irq(c, m);
        sys.advancing_for_device = false;
        sh4::run_guest(c, m, [](sh4::Ctx& nested, Memory& ram) {
            sh4::deliver_irq(nested, ram);
            ++nested.r[1];
        });
        sh4::deliver_irq(c, m);
        FAIL("expected a dispatch before further guest execution");
    };
    const auto resume = [](sh4::Ctx& c, Memory& m, std::uint32_t) {
        ++c.r[0];
        sh4::deliver_irq(c, m);
    };
    const sh4::FunctionEntry fn{entry, run, nullptr, 0, loop + 2, resume};
    sh4::register_functions(&fn, 1);
    System sys;
    sys.install();
    unsigned dispatches = 0;
    sh4::run_with_dispatch(sys.ctx, sys.memory, entry, [&](std::uint32_t& pc) {
        REQUIRE(sys.take_vblank_dispatch());
        CHECK_FALSE(sys.take_vblank_dispatch());
        CHECK(pc == loop);
        CHECK(sys.sched.now() == 7);
        ++dispatches;
    });
    CHECK(dispatches == 1);
    CHECK(sys.ctx.r[0] == 1);
    CHECK(sys.ctx.r[1] == 1);
}

TEST_CASE("dispatch: a saved trap resumes through RTE without a live host frame") {
    constexpr std::uint32_t entry = 0x8C0F6000u;
    constexpr std::uint32_t handler = entry + 0x100;
    const auto run = [](sh4::Ctx& c, Memory& m) {
        auto& sys = static_cast<System&>(*sh4::hooks());
        c.pc = entry + 2;
        sys.request_vblank_dispatch();
        sys.on_trapa(c, m, 3);
        FAIL("handler must enter through the dispatcher");
    };
    const auto resume = [](sh4::Ctx& c, Memory&, std::uint32_t) { ++c.r[2]; };
    const auto trap = [](sh4::Ctx& c, Memory& m) { sh4::rte(c, m); };
    const sh4::FunctionEntry table[] = {{entry, run, nullptr, 0, entry + 4, resume},
                                        {handler, trap, nullptr, 0, handler + 2}};
    sh4::register_functions(table, 2);
    System sys;
    sys.install();
    sys.ctx.vbr = entry;
    sys.ctx.r[15] = 0x8C100000u;
    Checkpoint saved({}, 0, Checkpoint::Scope::Devices);
    unsigned calls = 0;
    sh4::run_with_dispatch(sys.ctx, sys.memory, entry, [&](std::uint32_t& pc) {
        if (++calls == 1) {
            REQUIRE(pc == handler);
            REQUIRE(sys.take_vblank_dispatch());
            REQUIRE(sys.nesting == 1);
            sys.capture(saved);
            saved.finish();
        } else {
            REQUIRE(calls == 2);
            CHECK(pc == entry + 2);
            CHECK(sys.nesting == 0);
        }
    });
    CHECK(calls == 2);
    CHECK(sys.ctx.r[2] == 1);
    Checkpoint empty({}, 0, Checkpoint::Scope::Devices);
    sys.capture(empty);
    Checkpoint restore(saved.image(), 0, Checkpoint::Scope::Devices);
    sys.capture(restore);
    restore.restore();
    REQUIRE(sys.nesting == 1);
    CHECK(sys.frame_pcs.at(0) == entry + 2);
    CHECK(sys.frame_sps.at(0) == 0x8C100000u);
    Checkpoint clear(empty.image(), 0, Checkpoint::Scope::Devices);
    sys.capture(clear);
    clear.restore();
    CHECK(sys.nesting == 0);
    CHECK(sys.frame_pcs.empty());
    CHECK(sys.frame_sps.empty());
}
#endif
