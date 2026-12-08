#include "aw/g1_dma.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace dream::aw {
namespace {
constexpr std::uint32_t kGdStar = 0x04, kGdLen = 0x08, kGdDir = 0x0C, kGdEn = 0x14, kGdSt = 0x18;
}

G1Dma::G1Dma(sched::Scheduler& sched, holly::Intc& intc, mem::DcMemory& memory,
             BoardDmaSource& source)
    : sched_(sched), intc_(intc), memory_(memory), source_(source) {
    event_ = sched_.add("g1dma", [this](std::uint64_t, std::uint64_t) { step(); });
}

std::uint32_t G1Dma::read(std::uint32_t addr, unsigned size) {
    const std::uint32_t off = (addr - kBase) & 0xFFu;
    (void)size;
    switch (off & ~3u) {
        case kGdStar:
            return gdstar_;
        case kGdLen:
            return gdlen_;
        case kGdDir:
            return gddir_;
        case kGdEn:
            return gden_;
        case kGdSt:
            ++stats_.gdst_reads;
            if (gdst_)
                ++stats_.gdst_busy;
            return gdst_;
        case 0xF4:  // SB_GDSTARD: where the transfer ends
            return gdstard_;
        case 0xF8:  // SB_GDLEND: how many bytes it has moved
            return gdst_ ? 0u : gdlen_;
        default:
            return 0;  // status counters and the like read as zero, as in MAME
    }
}

void G1Dma::write(std::uint32_t addr, std::uint32_t value, unsigned size) {
    const std::uint32_t off = (addr - kBase) & 0xFFu;
    (void)size;
    switch (off & ~3u) {
        case kGdStar:
            gdstar_ = value;
            return;
        case kGdLen:
            gdlen_ = value;
            return;
        case kGdDir:
            gddir_ = value & 1u;
            return;
        case kGdEn:
            gden_ = value & 1u;
            return;
        case kGdSt: {
            const std::uint32_t was = gdst_;
            gdst_ = value & 1u;
            if (!was && gdst_ && gden_)
                start();
            else if (was && !gdst_)
                gdstard_ = gdstar_ + gdlen_;  // an abort still leaves the end address readable
            return;
        }
        default:
            return;  // 0x80..0xB8 are write-only counters the emulation does not need
    }
}

void G1Dma::start() {
    transfer_address_ = gdstar_;
    transfer_left_ = (gdlen_ + 30u) & ~30u;  // low bits ignored, the bus moves 32-byte blocks
    gdstard_ = gdstar_ + gdlen_;
    ++stats_.transfers;
    if (std::getenv("DREAM_AW_G1_TRACE"))
        std::fprintf(stderr, "g1 dma start dest=%08x len=%06x\n", gdstar_, gdlen_);
    // The interrupt lands when the transfer starts and SB_GDST reads busy until the last block is
    // in RAM, which is the window a loader's read helper waits on. Even the first block waits for
    // the bus: completing it inline makes a short transfer look instant and the title's polling
    // loop takes a different branch than the hardware would give it.
    intc_.raise(holly::Irq::GdromDma);
    const std::uint64_t delay =
        fast_load_
            ? kFastLoadCycles
            : std::max<std::uint64_t>(
                  1, static_cast<std::uint64_t>(std::min<std::uint32_t>(
                         transfer_left_, kStepBytes)) *
                         kCyclesPerByte);
    sched_.request(event_, delay);
}

void G1Dma::step() {
    if (!transfer_left_) {
        gdst_ = 0;
        return;
    }
    const std::uint32_t chunk =
        fast_load_ ? transfer_left_ : std::min<std::uint32_t>(transfer_left_, kStepBytes);
    std::uint32_t done = 0;
    while (done < chunk) {
        const std::uint8_t* base = nullptr;
        std::uint32_t limit = 0;
        if (!source_.block(base, limit) || limit == 0)
            break;
        const std::uint32_t take = std::min({limit, chunk - done, 32u});
        for (std::uint32_t i = 0; i + 4 <= take; i += 4) {
            std::uint32_t word = 0;
            std::memcpy(&word, base + i, 4);
            memory_.write32(transfer_address_ + i, word);
        }
        transfer_address_ += take;
        done += take;
        source_.advance(take);
        stats_.bytes += take;
    }
    // The board pads a short transfer with zeroes rather than leaving stale RAM.
    for (; done < chunk; done += 32) {
        const std::uint32_t take = std::min<std::uint32_t>(32, chunk - done);
        for (std::uint32_t i = 0; i + 4 <= take; i += 4)
            memory_.write32(transfer_address_ + i, 0);
        transfer_address_ += take;
        stats_.zero_filled += take;
    }
    transfer_left_ -= chunk;
    if (!transfer_left_) {
        gdst_ = 0;
        return;
    }
    sched_.request(event_, static_cast<std::uint64_t>(chunk) * kCyclesPerByte);
}

}  // namespace dream::aw


