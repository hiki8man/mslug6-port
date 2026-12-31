#include "dream/runtime/system.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/fenv.h"
#include "dream/runtime/hle/bios.h"
#include "dream/runtime/sh4/dispatch.h"
#include "dream/runtime/sh4/ops.h"
#ifdef DREAM_RUNTIME_INTERPRETER
#include "dream/runtime/devinterp/interpreter.h"
#endif

namespace dream {

System::System() : tmu(sched, intc), holly(intc), spg(sched, holly) {
    memory.map_p4(sh4::Intc::kBase, sh4::Intc::kBase + 0x10, &intc);
    memory.map_p4(sh4::Tmu::kBase, sh4::Tmu::kEnd, &tmu);
    memory.map_mmio(holly::Intc::kBase, holly::Intc::kEnd, &holly);
    memory.map_mmio(pvr::Spg::kRegLo, pvr::Spg::kRegHi, &spg);
    memory.map_mmio(pvr::Spg::kStatus, pvr::Spg::kStatus + 4, &spg);
    reset();
}

System::~System() {
    if (sh4::hooks() == this)
        sh4::set_hooks(nullptr);
}

#ifdef DREAM_NETPLAY
bool System::can_dispatch(const sh4::Ctx& c) const noexcept {
    return !advancing_for_device && nesting == dispatched_depth_ && sh4::owns_dispatch_loop(c);
}

bool System::take_vblank_dispatch() {
    if (!vblank_pending())
        return false;
    if (!can_dispatch(ctx))
        throw std::runtime_error("nested rollback dispatch");
    boundary_ = Boundary::Running;
    return true;
}
#endif

void System::capture(Checkpoint& slot) {
    slot.keep(ctx);
#ifdef DREAM_NETPLAY
    // Local saves retain their original layout. A rollback can land inside an
    // interrupt, including one suspended by another handler. Preserve the guest
    // return pairs only, and replace even a nonempty stack with an empty one.
    if (boundary_ != Boundary::Disabled) {
        slot.require(boundary_ == Boundary::Running && !advancing_for_device &&
                     nesting == dispatched_depth_ && frame_pcs.size() == nesting &&
                     frame_sps.size() == nesting);
        auto pcs = slot.sequence(frame_pcs);
        auto sps = slot.sequence(frame_sps);
        if (slot.reading()) {
            slot.require(pcs.size() == sps.size());
            slot.on_restore([this, pcs = std::move(pcs), sps = std::move(sps)] {
                frame_pcs = pcs;
                frame_sps = sps;
                nesting = dispatched_depth_ = static_cast<unsigned>(pcs.size());
            });
        }
    }
#endif
    memory.capture(slot);
    sched.capture(slot);
    intc.capture(slot);
    tmu.capture(slot);
    holly.capture(slot);
    spg.capture(slot);
    // The register banks are already in their captured order. Only reapply the host FP mode.
    slot.on_restore([this] { fenv::apply(fenv::from_fpscr(ctx.fpscr)); });
}

void System::reset() {
    ctx = sh4::Ctx{};
    ctx.sr = 0x700000F0u;
    sh4::write_fpscr(ctx, 0x00040001u);
    ctx.next_event = 0;
    tmu.reset();
    holly.reset();
    spg.reset();
    interrupts_delivered = traps_taken = 0;
    nesting = max_nesting = 0;
    frame_pcs.clear();
    frame_sps.clear();
#ifdef DREAM_NETPLAY
    boundary_ = Boundary::Disabled;
    dispatched_depth_ = 0;
#endif
}

void System::install() {
    sh4::set_hooks(this);
    // Devices live in the present: bring the scheduler up to the guest clock before any register
    // access, so timers and drive status reflect the cycles emitted code has accumulated since the
    // last interrupt poll. Guarded because an event run here may itself touch a device.
    memory.on_device_access = [this] {
        if (advancing_for_device || sched.now() >= ctx.cycles)
            return;
        advancing_for_device = true;
        sched.advance_to(ctx.cycles);
        advancing_for_device = false;
    };
}

void System::arm_next_poll(sh4::Ctx& c) noexcept {
    // Poll again when the next event is due, or immediately if something is already deliverable.
    c.next_event = intc.select(sh4::read_sr(c)) ? c.cycles : sched.next_deadline();
    // DREAM_IRQ_PHASE=N: shift every poll deadline by N cycles. A title that only misbehaves when
    // an interrupt lands on one particular instruction is found by sweeping this.
    static const char* phase = std::getenv("DREAM_IRQ_PHASE");
    if (phase)
        c.next_event += static_cast<std::uint64_t>(std::strtoull(phase, nullptr, 0));
}

// SH-4 exception entry (SH7750 manual 5.x; Flycast Do_Interrupt): SSR/SPC/SGR saved, BL, MD and
// RB set (bank swap), then enter the handler at VBR + offset.
bool System::enter_exception(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t vector_offset) {
    c.ssr = sh4::read_sr(c);
    c.spc = c.pc;
    c.sgr = c.r[15];
    sh4::write_sr(c, c.ssr | sh4::SR_BL | sh4::SR_MD | sh4::SR_RB);
    const std::uint32_t handler = c.vbr + vector_offset;
#ifdef DREAM_DEV_INTERPRETER
    if (m.observer)
        m.observer->transfer(c.spc, handler, 'x');
#endif
    c.pc = handler;
#ifdef DREAM_NETPLAY
    const bool dispatch = boundary_ != Boundary::Disabled && can_dispatch(c);
#endif
    ++nesting;
    max_nesting = std::max(max_nesting, nesting);
    frame_pcs.push_back(c.spc);
    frame_sps.push_back(c.sgr);
#ifdef DREAM_NETPLAY
    // Hand off to run_guest before calling any handler code. Keep the original
    // poll deadline until the handler polls or returns via RTE.
    if (dispatch) {
        ++dispatched_depth_;
        return true;
    }
#endif
    // A non-local return inside the handler unwinds through here: keep the frame books straight.
    struct Frame {
        System& s;
        ~Frame() {
#ifdef DREAM_NETPLAY
            if (!s.nesting)  // a task switch already discarded the entire stack
                return;
#endif
            s.frame_pcs.pop_back();
            s.frame_sps.pop_back();
            --s.nesting;
        }
    } frame{*this};
    static const bool trace = std::getenv("DREAM_TRACE_NONLOCAL") != nullptr;
    const std::uint32_t pr_before = c.pr, sp_before = c.r[15];
    if (trace)
        std::fprintf(stderr, "irq: vector 0x%03x at pc 0x%08x pr 0x%08x r15 0x%08x nesting %u\n",
                     vector_offset, c.spc, c.pr, c.r[15], nesting);
    struct Report {
        const bool on;
        sh4::Ctx& c;
        std::uint32_t pr, sp;
        ~Report() {
            if (on)
                std::fprintf(stderr, "irq done: pr 0x%08x -> 0x%08x, r15 0x%08x -> 0x%08x\n", pr,
                             c.pr, sp, c.r[15]);
        }
    } report{trace, c, pr_before, sp_before};
#ifdef DREAM_DEV_INTERPRETER
    if (interpret_all) {
        devinterp::Options iopt;
        iopt.call_translated = false;
        iopt.native_lo = hle::Bios::kHookSystem;
        iopt.native_hi = hle::Bios::kHookGd2 + 2;
        devinterp::run(c, m, 0, iopt, nullptr);  // the handler's RTE ends the run
    } else
#endif
        sh4::call_indirect(c, m, handler);  // returns after the handler's RTE
    return false;
}

unsigned System::deliver_pending(sh4::Ctx& c, ::dream::Memory& m) {
    unsigned delivered = 0;
    if (deliver_pending_impl(c, m, delivered))
        sh4::nonlocal_return(c, m, c.pc);
    return delivered;
}

bool System::deliver_pending_impl(sh4::Ctx& c, ::dream::Memory& m, unsigned& delivered) {
    while (auto sel = intc.select(sh4::read_sr(c))) {
        memory.intevt = sel->intevt;
        ++interrupts_delivered;
        ++delivered;
        if (enter_exception(c, m, 0x600))
            return true;
        if (delivered > 64)  // a handler that never clears its source would loop forever
            break;
    }
    return false;
}

void System::on_poll(sh4::Ctx& c, ::dream::Memory& m) {
    if (poll_dispatch(c, m))
        sh4::nonlocal_return(c, m, c.pc);
}

bool System::poll_dispatch(sh4::Ctx& c, ::dream::Memory& m) {
#ifdef DREAM_NETPLAY
    const auto pc = c.pc;
#endif
    if (c.cycles > sched.now())
        sched.advance_to(c.cycles);  // devices raise their interrupts here

    unsigned delivered = 0;
    if (deliver_pending_impl(c, m, delivered))
        return true;
    arm_next_poll(c);
#ifdef DREAM_NETPLAY
    // A masked IRQ, or a VBlank raised during MMIO, may leave us in the same
    // translated block. Finish device work before unwinding at this poll.
    if (vblank_pending() && c.pc == pc && can_dispatch(c))
        return true;
#endif
    return false;
}

void System::on_trapa(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t imm) {
    memory.tra = (imm & 0xFFu) << 2;
    memory.expevt = 0x160;
    ++traps_taken;
    if (enter_exception(c, m, 0x100))
        sh4::nonlocal_return(c, m, c.pc);
    arm_next_poll(c);
}

void System::on_rte(sh4::Ctx& c, ::dream::Memory& m) {
    if (rte_dispatch(c, m))
        sh4::nonlocal_return(c, m, c.pc);
}

bool System::rte_dispatch(sh4::Ctx& c, [[maybe_unused]] ::dream::Memory& m) {
    const bool switched =
        !frame_pcs.empty() && (c.spc != frame_pcs.back() || c.r[15] != frame_sps.back());
    sh4::write_sr(c, c.ssr);
    c.pc = c.spc;
    if (switched) {
        // The handler resumes a different context (Katana's scheduler ran inside the VBlank
        // handler): the interrupted host frames belong to the suspended task. Drop them and let
        // run_guest re-enter the resumed task at its SPC (docs/emitter-design.md, "Non-local
        // returns"). The delivery frame's bookkeeping unwinds through enter_exception.
        ++task_switch_rtes;
        if (std::getenv("DREAM_TRACE_SWITCH") && (c.spc >> 24) >= 0x8Fu)
            std::fprintf(stderr,
                         "switch to bad spc=%08x sp=%08x from pc=%08x (saved spc %08x sp %08x)\n",
                         c.spc, c.r[15], c.pc, frame_pcs.back(), frame_sps.back());
        if (first_switches.size() < 8)
            first_switches.push_back({frame_pcs.back(), frame_sps.back(), c.spc, c.r[15]});
#ifdef DREAM_NETPLAY
        if (dispatched_depth_) {
            frame_pcs.clear();
            frame_sps.clear();
            nesting = dispatched_depth_ = 0;
        }
#endif
        return true;
    }
#ifdef DREAM_NETPLAY
    if (dispatched_depth_ && nesting == dispatched_depth_) {
        frame_pcs.pop_back();
        frame_sps.pop_back();
        --nesting;
        --dispatched_depth_;
        const auto target = c.pc;
        unsigned delivered = 0;
        if (deliver_pending_impl(c, m, delivered))
            return true;  // the new IRQ handler takes priority over the resumed task
        arm_next_poll(c);
        c.pc = target;
        return true;
    }
#endif
    // The emitted `return` after rte() unwinds to enter_exception's call site.
    return false;
}

namespace {

void record_miss(System& sys, std::uint32_t target, std::uint32_t from, bool resume) {
    sys.untranslated.record(target, resume ? System::kMissingResume : System::kMissingCall, false);
    if (sys.untranslated_sites.size() < 32)
        sys.untranslated_sites.emplace_back(target, from);
    try {
        if (sys.on_translation_miss)
            sys.on_translation_miss(target, from, resume);
    } catch (...) {
        // Never replace the original guest fault or prevent fallback.
    }
}

#ifdef DREAM_RUNTIME_INTERPRETER
void run_fallback(System& sys, sh4::Ctx& c, Memory& m, std::uint32_t return_to, bool resume) {
    // A scheduler switch can unwind this call before the interpreted function returns.
    // Keep diagnostics for the work already done even in that case.
    struct Counters {
        System& system;
        std::uint32_t entry;
        bool resume;
        devinterp::Stats stats{};
        ~Counters() {
            system.interpreter_runs += stats.runs;
            system.interpreted_instructions += stats.instructions;
            system.interpreter_native_calls += stats.native_calls;
            if (system.on_fallback_complete) {
                try {
                    system.on_fallback_complete(entry, resume, stats.instructions);
                } catch (...) {
                    // A diagnostic sink must not mask a guest fault or a scheduler unwind.
                }
            }
        }
    } counters{sys, c.pc, resume};
    devinterp::Options opt;
    opt.main_ram_only = true;
    opt.resume_dispatch = resume;
    opt.missing_call = [&sys](std::uint32_t target, std::uint32_t from) {
        record_miss(sys, target, from, false);
    };
    devinterp::run(c, m, return_to, opt, &counters.stats);
}
#endif

}  // namespace

void System::on_untranslated(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t target) {
    record_miss(*this, target, c.pc, false);
#ifdef DREAM_RUNTIME_INTERPRETER
    c.pc = target;
    run_fallback(*this, c, m, c.pr, false);
#else
    (void)m;
    char buf[96];
    std::snprintf(buf, sizeof buf, "untranslated call target 0x%08x from pc 0x%08x", target, c.pc);
    throw UntranslatedCall(target, c.pc, buf);
#endif
}

void System::on_resume(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t pc) {
    record_miss(*this, pc, c.pc, true);
#ifdef DREAM_RUNTIME_INTERPRETER
    // There is no caller to return to after a non-local resume.
    c.pc = pc;
    run_fallback(*this, c, m, 0xFFFFFFFFu, true);
#else
    (void)m;
    char buf[96];
    std::snprintf(buf, sizeof buf, "cannot resume at 0x%08x (non-local return from pc 0x%08x)", pc,
                  c.pc);
    throw UntranslatedCall(pc, c.pc, buf);
#endif
}

}  // namespace dream
