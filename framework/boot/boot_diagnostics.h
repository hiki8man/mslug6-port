#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "dream/runtime/aica/aica.h"
#include "dream/runtime/hle/bios.h"
#include "dream/runtime/holly/g2dma.h"
#include "dream/runtime/holly/sysblock.h"
#include "dream/runtime/maple/maple.h"
#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/pvr/core.h"
#include "dream/runtime/sh4/dmac.h"
#include "dream/runtime/system.h"
#include "dream/translator/config/game_config.h"

#include "aw/aw_pad.h"

namespace dream::boot {

struct BootOptions;

struct CpuSample {
    std::uint64_t cycles;
    std::uint32_t pc, r15, r10, sr, pr;
};

// Serial port Katana's debug output goes to (SCIF, 0xFFE80000): transmitted bytes are kept for
// the report; status reads say the FIFO is empty so polling senders never wait.
struct SerialCapture final : dream::mem::MmioHandler {
    std::string transmitted;
    std::uint32_t read(std::uint32_t addr, unsigned) override {
        switch (addr & 0xFFu) {
            case 0x10:
                return 0x0060u;  // SCFSR2: TEND | TDFE
            default:
                return 0;
        }
    }
    void write(std::uint32_t addr, std::uint32_t value, unsigned) override {
        if ((addr & 0xFFu) == 0x0C)
            transmitted.push_back(static_cast<char>(value & 0xFFu));
    }
};

void print_guest_backtrace();

std::string report_text(dream::System& sys, dream::hle::Bios& bios, const dream::pvr::Core& pvr,
                        const char* stop, double host_seconds, std::span<const char> image,
                        std::uint32_t image_base, const dream::maple::Bus& maple,
                        const dream::aw::Pad* pad_ptr, const dream::maple::MemoryCard* card_ptr,
                        const dream::aica::Aica& aica, const dream::holly::G2Dma& g2,
                        const dream::holly::SysBlock& sb, const dream::sh4::Dmac& dmac);

std::string suggest_entries(dream::System& sys, std::uint32_t image_base, std::size_t image_size,
                            const std::vector<std::uint32_t>& known);

std::string suggest_relocations(dream::System& sys, std::span<const char> image,
                                std::uint32_t image_base, std::uint32_t load_address,
                                const std::vector<std::uint8_t>& ipbin,
                                const std::vector<dream::translator::Relocation>& known);

void write_wav_file(const std::string& path, const std::vector<std::int16_t>& pcm);

void write_end_of_run_outputs(
    const char* argv0, const BootOptions& opt, const dream::translator::GameConfig& cfg,
    dream::System& sys, dream::hle::Bios& bios, const dream::pvr::Core& pvr, const char* stop,
    double host_s, std::span<const char> bytes, const std::vector<std::uint8_t>& ipbin,
    const dream::maple::Bus& maple, const dream::aw::Pad* pad_ptr,
    const dream::maple::MemoryCard* card_ptr, const dream::aica::Aica& aica,
    const dream::holly::G2Dma& g2, const dream::holly::SysBlock& sysblock,
    const dream::sh4::Dmac& dmac, const SerialCapture& scif,
    const std::unordered_map<std::uint32_t, std::uint64_t>& arm_pcs,
    const std::vector<std::int16_t>& pcm, const std::vector<CpuSample>& samples);

}  // namespace dream::boot
