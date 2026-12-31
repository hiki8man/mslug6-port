// WP2.7: the runtime interpreter as the function-table miss handler, and the strict configuration's
// fault instead. Guest code is hand-assembled into RAM; addresses are chosen so nothing here
// collides with the translated stand-ins other tests register.
#include <initializer_list>

#include "dream/runtime/sh4/ops.h"
#include "dream/runtime/system.h"

#include "doctest.h"
#ifdef DREAM_RUNTIME_INTERPRETER
#include "dream/runtime/devinterp/interpreter.h"
#endif

using namespace dream;

namespace {

#ifdef DREAM_RUNTIME_INTERPRETER
void put(Memory& m, std::uint32_t at, std::initializer_list<std::uint16_t> words) {
    for (std::uint16_t w : words) {
        m.write16(at, w);
        at += 2;
    }
}
#endif

// Translated stand-ins. `caller` does what emitted code does at a jsr whose target the table
// cannot resolve: sets PR to the return address, PC to the call site, and goes through
// call_indirect. `leaf` is a translated callee for interpreted code to call natively.
void caller(sh4::Ctx& c, Memory& m) {
    c.pr = 0x8C030008u;
    c.pc = 0x8C030004u;
    sh4::call_indirect(c, m, 0x8C020000u);
    c.r[7] = 0x77u;  // runs after the interpreted callee returned
}
void leaf(sh4::Ctx& c, Memory&) {
    c.r[1] += 100u;
}

const sh4::FunctionEntry kFns[] = {{0x8C030000u, caller}, {0x8C030100u, leaf}};
struct Registrar {
    Registrar() { sh4::register_functions(kFns, 2); }
} g_registrar;

}  // namespace

#ifdef DREAM_RUNTIME_INTERPRETER

TEST_CASE("devinterp: FADD dependency and RTS slot match the AOT PR costs") {
    System sys;
    sys.install();
    auto& c = sys.ctx;
    sh4::write_sr(c, 0x700000F0u);
    put(sys.memory, 0x8C020000u, {0xF020, 0xF040, 11, 9});
    for (unsigned pr : {0u, 1u}) {
        sh4::write_fpscr(c, pr ? sh4::FPSCR_PR : 0u);
        const auto start = c.cycles;
        sh4::call_indirect(c, sys.memory, 0x8C030000u);
        CHECK(c.cycles - start == (pr ? 12u : 7u));
    }
    fenv::reset_host();
    sh4::set_hooks(nullptr);
}

TEST_CASE("devinterp: FP misses use the same rounded and flushed square roots as translated code") {
    System sys;
    sys.install();
    auto& c = sys.ctx;
    sh4::write_sr(c, 0x700000F0u);
    // fsqrt fr4 ; fsrra fr6 ; rts ; nop
    put(sys.memory, 0x8C020000u, {0xF46Du, 0xF67Du, 0x000Bu, 0x0009u});
    sh4::write_fpscr(c, fenv::kFpscrDnBit);
    c.fr[4] = sh4::u2f(0x80000001u);
    c.fr[6] = sh4::u2f(1u);
    sh4::call_indirect(c, sys.memory, 0x8C030000u);
    const auto zero = sh4::f2u(c.fr[4]);
    const auto infinity = sh4::f2u(c.fr[6]);
    // Reuse the same missing target after changing precision and rounding.
    put(sys.memory, 0x8C020000u, {0xF46Du, 0x000Bu, 0x0009u});
    sh4::write_fpscr(c, sh4::FPSCR_PR | 1u);
    sh4::set_dr(c, 4, 2.0);
    sh4::call_indirect(c, sys.memory, 0x8C030000u);
    fenv::reset_host();
    sh4::set_hooks(nullptr);
    CHECK(zero == 0x80000000u);
    CHECK(infinity == 0x7f800000u);
    CHECK(sh4::f2u(c.fr[4]) == 0x3ff6a09eu);
    CHECK(sh4::f2u(c.fr[5]) == 0x667f3bccu);
    CHECK(sys.interpreter_runs == 2);
}

TEST_CASE(
    "devinterp: an untranslated callee runs from memory and returns to the translated caller") {
    System sys;
    sys.install();
    auto& c = sys.ctx;
    sh4::write_sr(c, 0x700000F0u);
    // mov.l @r4,r0 ; add #5,r0 ; rts ; add #1,r0 (in the delay slot)
    put(sys.memory, 0x8C020000u, {0x6042u, 0x7005u, 0x000Bu, 0x7001u});
    sys.memory.write32(0x8C100000u, 40u);
    c.r[4] = 0x8C100000u;
    sh4::call_indirect(c, sys.memory, 0x8C030000u);
    CHECK(c.r[0] == 46u);
    CHECK(c.r[7] == 0x77u);
    CHECK(sys.untranslated.total() == 1);
    CHECK(sys.interpreter_runs == 1);
    CHECK(sys.interpreted_instructions == 4);
    CHECK(sys.interpreter_native_calls == 0);
    sh4::set_hooks(nullptr);
}

TEST_CASE("devinterp: interpreted code calls a translated function natively and resumes") {
    System sys;
    sys.install();
    auto& c = sys.ctx;
    sh4::write_sr(c, 0x700000F0u);
    // The shape every compiler emits around a call: PR saved and restored across the jsr.
    // sts.l pr,@-r15 ; mov.l @(3,pc),r2 -> 0x8C030100 ; jsr @r2 ; nop ; lds.l @r15+,pr ; rts ; nop
    // ; (pad) ; literal
    put(sys.memory, 0x8C020000u,
        {0x4F22u, 0xD203u, 0x420Bu, 0x0009u, 0x4F26u, 0x000Bu, 0x0009u, 0x0009u});
    sys.memory.write32(0x8C020010u, 0x8C030100u);
    c.r[15] = 0x8C00F400u;  // a stack for the PR save
    c.r[1] = 5u;
    sh4::call_indirect(c, sys.memory, 0x8C030000u);
    CHECK(c.r[1] == 105u);
    CHECK(c.r[7] == 0x77u);
    CHECK(c.r[15] == 0x8C00F400u);  // balanced
    CHECK(sys.interpreter_native_calls == 1);
    CHECK(sys.interpreted_instructions == 7);  // sts.l, mov.l, jsr, nop, lds.l, rts, nop
    sh4::set_hooks(nullptr);
}

TEST_CASE("devinterp: a missing nested callee is logged without a second interpreter") {
    System sys;
    sys.install();
    auto& c = sys.ctx;
    sh4::write_sr(c, 0x700000F0u);
    // Save PR, call through R2, restore PR, return.
    put(sys.memory, 0x8C020000u, {0x4F22u, 0x420Bu, 0x0009u, 0x4F26u, 0x000Bu, 0x0009u});
    put(sys.memory, 0x8C020100u, {0x000Bu, 0xE02Au});  // rts with mov #42,r0
    c.r[15] = 0x8C00F400u;
    c.r[2] = 0x8C020100u;
    unsigned hits = 0;
    sys.on_translation_miss = [&](std::uint32_t target, std::uint32_t from, bool resume) {
        CHECK_FALSE(resume);
        CHECK(target == (hits ? 0x8C020100u : 0x8C020000u));
        CHECK(from == (hits ? 0x8C020002u : 0x8C030004u));
        ++hits;
    };
    sh4::call_indirect(c, sys.memory, 0x8C030000u);
    CHECK(c.r[0] == 42u);
    CHECK(hits == 2);
    CHECK(sys.untranslated.total() == 2);
    CHECK(sys.interpreter_runs == 1);
    sh4::set_hooks(nullptr);
}

TEST_CASE("devinterp: an untranslated interrupt handler runs in bank 1 and its RTE unwinds") {
    System sys;
    sys.install();
    auto& c = sys.ctx;
    c.vbr = 0x8C040000u;  // handler at VBR+0x600, an address with no translation
    sh4::write_sr(c, 0x40000000u);
    sys.memory.write32(0xA05F6930u, 0x8u);  // IML6NRM: VBlank-in -> IRL9
    // mov #8,r1 ; mov.l @(2,pc),r0 -> SB_ISTNRM ; mov.l r1,@r0 (acknowledge) ; mov #0x11,r2 ;
    // rte ; nop ; literal 0xA05F6900
    put(sys.memory, 0x8C040600u, {0xE108u, 0xD002u, 0x2012u, 0xE211u, 0x002Bu, 0x0009u});
    sys.memory.write32(0x8C04060Cu, 0xA05F6900u);
    c.r[2] = 0x2222u;  // bank 0 value, must survive
    sys.holly.raise(holly::Irq::VBlankIn);
    c.cycles = 100;
    c.next_event = 0;
    sh4::deliver_irq(c, sys.memory);
    CHECK(sys.interrupts_delivered == 1);
    CHECK(sys.interpreter_runs == 1);
    CHECK(!sys.holly.raised(holly::Irq::VBlankIn));  // acknowledged by the interpreted handler
    CHECK(c.r_bank[2] == 0x11u);                     // written while RB was set
    CHECK(c.r[2] == 0x2222u);                        // bank 0 restored by RTE
    CHECK(sh4::read_sr(c) == 0x40000000u);
    CHECK(sys.nesting == 0);
    sh4::set_hooks(nullptr);
}

TEST_CASE("fallback: a resumed call returns through the dispatcher after a nested miss") {
    System sys;
    sys.install();
    auto& c = sys.ctx;
    sh4::write_sr(c, 0x700000F0u);
    c.r[15] = 0x8C00F400u;
    c.r[2] = 0x8C020100u;
    c.pr = 0x8C030100u;
    put(sys.memory, 0x8C020000u, {0x4F22u, 0x420Bu, 0x0009u, 0x4F26u, 0x000Bu, 0x7001u});
    put(sys.memory, 0x8C020100u, {0x000Bu, 0xE02Au});
    unsigned completed = 0;
    sys.on_fallback_complete = [&](std::uint32_t addr, bool resume, std::uint64_t count) {
        CHECK(addr == 0x8C020000u);
        CHECK(resume);
        CHECK(count == 8);
        ++completed;
    };
    sh4::run_guest(c, sys.memory,
                   [](sh4::Ctx& ctx, Memory& m) { sh4::nonlocal_return(ctx, m, 0x8C020000u); });
    CHECK(c.r[0] == 43);
    CHECK(completed == 1);
    CHECK(sys.untranslated.total() == 2);
    sh4::set_hooks(nullptr);
}

TEST_CASE("fallback: only aligned main RAM may be fetched, including delay slots and jumps") {
    System sys;
    sys.install();
    auto& c = sys.ctx;
    c.pr = 0x8C010100u;
    for (auto addr : {0x8C010011u, 0u, 0xA05F6900u, 0xE0000000u, 0xFFFFFFFFu})
        CHECK_THROWS_AS(sys.on_untranslated(c, sys.memory, addr), UntranslatedCall);
    CHECK(sys.interpreted_instructions == 0);
    put(sys.memory, 0x8C020000u, {0x000Bu, 0xE04Du});
    for (auto addr : {0x8C020000u, 0xAC020000u, 0x0C020000u}) {
        c.r[0] = 0;
        sys.on_untranslated(c, sys.memory, addr);
        CHECK(c.r[0] == 77);
    }
    put(sys.memory, 0x8C020000u, {0x422Bu, 0x0009u});  // jmp @r2
    c.r[2] = 0xA05F6900u;
    CHECK_THROWS_AS(sys.on_untranslated(c, sys.memory, 0x8C020000u), UntranslatedCall);
    sys.memory.write16(0x8FFFFFFEu, 0x000Bu);  // rts, delay slot outside RAM
    CHECK_THROWS_AS(sys.on_resume(c, sys.memory, 0x8FFFFFFEu), UntranslatedCall);
    sh4::set_hooks(nullptr);
}

TEST_CASE("devinterp: the step limit stops a runaway loop") {
    System sys;
    sys.install();
    auto& c = sys.ctx;
    put(sys.memory, 0x8C020000u, {0xAFFEu, 0x0009u});  // bra . ; nop
    c.pc = 0x8C020000u;
    devinterp::Options opt;
    opt.max_instructions = 50;
    devinterp::Stats st;
    CHECK(devinterp::run(c, sys.memory, 0x8C00FFF0u, opt, &st) == devinterp::Stop::StepLimit);
    CHECK(st.instructions >= 50);
    sh4::set_hooks(nullptr);
}

#else

TEST_CASE("release: an untranslated target is recorded and fatal") {
    System sys;
    sys.install();
    auto& c = sys.ctx;
    c.pc = 0x8C030004u;
    CHECK_THROWS_AS(sh4::call_indirect(c, sys.memory, 0x8C020000u), UntranslatedCall);
    CHECK(sys.untranslated.total() == 1);
    CHECK(sys.interpreter_runs == 0);
    sh4::set_hooks(nullptr);
}

#endif
