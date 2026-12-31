// SH-4 issue timing shared between translation and interpretation.
#pragma once

#include <cstdint>

#include "dream/translator/sh4/decoder.h"

namespace dream::sh4::timing {

// End a scheduling window before changing FPSCR or calling the scheduler.
// Branches close their windows separately, including any delay slot.
constexpr bool ends_window(Op op) noexcept {
    return op == Op::LDS_FPSCR || op == Op::LDS_L_FPSCR || op == Op::FSCHG || op == Op::FRCHG ||
           op == Op::TRAPA || op == Op::SLEEP;
}

// One straight-line region. The caller supplies the pre-instruction FPSCR bits, includes
// the delay slot, then adds taken_penalty() on the taken edge of a conditional branch.
// Discard outstanding dependencies at a region boundary. No host time or device state.
struct Pipeline {
    unsigned issue(const Instr& ins, bool pr = false, bool sz = false) noexcept;
    unsigned taken_penalty() const noexcept { return penalty_; }
    void reset() noexcept;
    // An LDS to FPSCR issues alone. Its F1 reservation and result latency
    // still apply to the next window. The previous window paid for issue.
    void restart_after(const Instr& ins) noexcept {
        reset();
        if (ins.op == Op::LDS_FPSCR || ins.op == Op::LDS_L_FPSCR)
            issue(ins);
    }

private:
    // Times relative to the beginning of this region. The live masks allow cheap resets.
    unsigned next_ = 0;
    unsigned ready_[64]{};
    unsigned no_overwrite_[32]{};
    unsigned wide_ready_[32]{};
    std::uint64_t prev_load_ = 0;
    std::uint64_t live_ = 0, from_ls_ = 0, from_fp_ = 0, locked_ = 0;
    std::uint64_t first_writes_ = 0;
    unsigned partner_groups_ = 0;
    unsigned slot_latency_ = 0, penalty_ = 0;
    bool conditional_ = false, fast_trc_ = false;

    // Resource reservations, bit 0 corresponding to the last issue cycle.
    unsigned f0_ = 0, f1_ = 0, shared_f1_ = 0, f3_ = 0, sx_ = 0, ma_ = 0;
};

}  // namespace dream::sh4::timing
