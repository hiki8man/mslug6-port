#include "boot/memory_slot.h"

#include "dream/runtime/sh4/dispatch.h"

#include "boot/boot.h"
#include "boot/boot_machine.h"

namespace dream::boot {

MemorySlot::MemorySlot(BootMachine& m, aw::Machine& board, Patches& patches,
                       const GameProfile& game, std::uint32_t next_pc)
    : next_pc_(next_pc) {
    m.sys.capture(state_);
    sh4::capture_dispatch(state_);
    m.bios.capture(state_);
    m.pvr.capture(state_);
    m.dmac.capture(state_);
    m.sysblock.capture(state_);
    m.g2.capture(state_);
    for (auto* file : {&m.g1, &m.pvrdma, &m.dma_triggers, &m.bsc, &m.ubc, &m.cpg, &m.rtc})
        file->capture(state_);
    m.maple.capture(state_);
    state_.keep(m.pad_ptr->state, m.pad_b_ptr->state, m.replay_next);
    m.aica.capture(state_);
    m.aica_rtc->capture(state_);
    board.capture(state_);
    patches.capture(state_);
    if (game.capture_state)
        game.capture_state(state_);
    // Keep guest-visible latched inputs but don't replay host key transitions.
    state_.on_restore([&m] {
        m.socd_p1.reset();
        m.socd_p2.reset();
    });
}

void MemorySlot::restore(std::uint32_t& next_pc) const {
    state_.restore();
    next_pc = next_pc_;
}

}  // namespace dream::boot
