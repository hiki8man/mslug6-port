// G1 bus DMA (the SH-4 side of the cart / GD-ROM interface) at 0x5F7400. On the Atomiswave the
// only device behind it is the ROM board, so a transfer is: GDSTAR/GDLEN/GDDIR/GDEN, then GDST
// goes 1, the ROM board's decrypted blocks are copied into main RAM in steps of at most 1 KB, and
// SB_GDST stays set until the last block has moved. Register layout and semantics follow MAME's
// sega/naomig1.cpp (BSD-3-Clause, Olivier Galibert); the pacing figures are the Atomiswave
// cartridge rate (about 7 MB/s, i.e. 27 SH-4 cycles per byte at 200 MHz), which is what the
// reference emulation and the working bring-up use.
#pragma once

#include <cstdint>

#include "aw/aw_rom_board.h"
#include "dream/runtime/holly/intc.h"
#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/sched/scheduler.h"

namespace dream::aw {

class G1Dma final : public mem::MmioHandler {
public:
    static constexpr std::uint32_t kBase = 0x005F7400u, kEnd = 0x005F7500u;
    // ~7.4 MB/s on the cartridge bus, in SH-4 cycles at 200 MHz (used when fast_load_ is false).
    static constexpr std::uint64_t kCyclesPerByte = 27;
    // One scheduler step moves at most this much in accurate mode. SB_GDST remains busy and
    // the completion interrupt stays clear through the intermediate steps.
    static constexpr std::uint32_t kStepBytes = 1024;
    // Fast-load mode preserves the async interrupt + brief SB_GDST busy window while completing
    // the full transfer in one short step (~1.28 us of guest time instead of ~7.4 MB/s).
    static constexpr std::uint64_t kFastLoadCycles = 256;

    G1Dma(sched::Scheduler& sched, holly::Intc& intc, mem::DcMemory& memory,
          BoardDmaSource& source);

    void set_fast_load(bool enabled) noexcept { fast_load_ = enabled; }
    bool fast_load() const noexcept { return fast_load_; }

    void capture(Checkpoint& slot) {
        slot.keep(gdstar_, gdlen_, gddir_, gden_, gdst_, gdstard_, transfer_address_,
                  transfer_left_, fast_load_);
    }

    std::uint32_t read(std::uint32_t addr, unsigned size) override;
    void write(std::uint32_t addr, std::uint32_t value, unsigned size) override;

    struct Stats {
        std::uint64_t transfers = 0, bytes = 0, zero_filled = 0, gdst_reads = 0, gdst_busy = 0;
    };
    const Stats& stats() const noexcept { return stats_; }

private:
    void start();
    void step();

    sched::Scheduler& sched_;
    holly::Intc& intc_;
    mem::DcMemory& memory_;
    BoardDmaSource& source_;
    std::uint32_t gdstar_ = 0, gdlen_ = 0, gddir_ = 0, gden_ = 0, gdst_ = 0;
    // SB_GDSTARD: the address the transfer ends at, read back by code that polls the cart DMA
    // instead of taking the interrupt. Returning zero here stalls a load loop forever.
    std::uint32_t gdstard_ = 0;
    std::uint32_t transfer_address_ = 0, transfer_left_ = 0;
    Stats stats_;
    int event_ = -1;
    bool fast_load_ = true;
};

}  // namespace dream::aw







