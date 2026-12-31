// SH-4 runtime fallback. Developer replay and tracing are separately optional.
#pragma once

#include <cstdint>
#include <functional>

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/ctx.h"

namespace dream::devinterp {

struct Options {
    // bsr/jsr/bsrf (and jmp/braf tail calls) whose target has a translation call it natively and
    // resume interpreting at the return address; off, everything is interpreted.
    bool call_translated = true;
    // Targets in [native_lo, native_hi) are always called natively even when call_translated is
    // off: the BIOS HLE hooks have no guest code behind them.
    std::uint32_t native_lo = 0, native_hi = 0;
    // A non-local return thrown by natively called code is caught and interpreting continues at
    // its target (the harness); off, it propagates to sh4::run_guest (the runtime).
    bool catch_nonlocal = false;
    std::uint64_t max_instructions = 0;  // 0 = unlimited
    // Runtime fallback only executes aligned instructions from main RAM. A resume has
    // no native caller frame. Return control to the dispatcher at the first outer RTS.
    bool main_ram_only = false;
    bool resume_dispatch = false;
    // Report calls that stay inside the interpreter, without recursing into the miss handler.
    std::function<void(std::uint32_t target, std::uint32_t from)> missing_call;
    // Optional disambiguation for several test images linked at the same guest address.
    sh4::GuestFn timing_owner = nullptr;
};

struct Stats {
    std::uint64_t runs = 0;
    std::uint64_t instructions = 0;  // interpreted, delay slots included
    std::uint64_t native_calls = 0;  // transfers handed to translated functions
};

enum class Stop {
    Returned,   // control reached `return_to`
    Rte,        // an RTE ran (exception handler done; the delivering frame resumes)
    StepLimit,  // Options::max_instructions reached
};

// Interprets from c.pc until control transfers to `return_to` (the PR the caller left), an RTE
// executes, or the step limit is hit. c.pc is the current instruction throughout (faults and
// traps see it). Polls the interrupt deadline like emitted code does: at entry, at back-edges and
// after calls.
Stop run(sh4::Ctx& c, ::dream::Memory& m, std::uint32_t return_to, const Options& opt = {},
         Stats* stats = nullptr);

}  // namespace dream::devinterp
