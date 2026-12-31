#pragma once

#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dream/runtime/aica/aica.h"
#include "dream/runtime/aica/rtc.h"
#include "dream/runtime/gdrom/disc.h"
#include "dream/runtime/hle/bios.h"
#include "dream/runtime/holly/g2dma.h"
#include "dream/runtime/holly/sysblock.h"
#include "dream/runtime/maple/maple.h"
#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/pvr/core.h"
#include "dream/runtime/sh4/dmac.h"
#include "dream/runtime/system.h"

#include "aw/aw_machine.h"
#include "aw/aw_pad.h"
#include "machine/config.h"
#include "machine/input_tape.h"
#include "machine/serial.h"
#include "machine/socd.h"
#include "patches/patches.h"

#ifdef DREAM_WITH_AUDIO
#include "dream/audio/sink.h"
#endif

namespace dream::boot {

struct BootOptions;
struct BootProfile;
struct GameProfile;

// Owns and wires all emulated hardware blocks, media, audio sink, and scripted/recorded input
// for a single board boot.
struct BootMachine {
    using Pad = dream::maple::ControllerState;

    std::unique_ptr<dream::gdrom::Disc> disc;
    std::vector<char> developer_program;
    std::span<const char> bytes;  // borrows the program image or developer_program for one boot
    std::vector<std::uint8_t> ipbin;

    dream::System sys;
    dream::hle::Bios bios;
    dream::pvr::Core pvr;
    dream::sh4::Dmac dmac;
    dream::holly::SysBlock sysblock;
    dream::holly::G2Dma g2;

    dream::mem::RegisterFile g1{0x005F7400u, 0x100 / 4};
    dream::mem::RegisterFile pvrdma{0x005F7C00u, 0x100 / 4};
    dream::mem::RegisterFile dma_triggers{0x005F6940u, 0x20 / 4};
    dream::mem::RegisterFile bsc{0xFF800000u, 0x50 / 4};
    dream::mem::RegisterFile ubc{0xFF200000u, 0x24 / 4};
    dream::mem::RegisterFile cpg{0xFFC00000u, 0x10 / 4};
    dream::mem::RegisterFile rtc{0xFFC80000u, 0x40 / 4};
    dream::mem::NullRegion cache_arrays;
    SerialCapture scif;

    dream::maple::Bus maple;
    dream::aw::Pad* pad_ptr = nullptr;
    dream::aw::Pad* pad_b_ptr = nullptr;
    dream::maple::MemoryCard* card_ptr = nullptr;

    dream::aica::Aica aica;
    std::unordered_map<std::uint32_t, std::uint64_t> arm_pcs;
    std::vector<std::int16_t> pcm;
#ifdef DREAM_WITH_AUDIO
    dream::audio::Sink sink;
#endif
    std::unique_ptr<dream::aica::Rtc> aica_rtc;
    int rtc_tick = -1;

    std::vector<std::pair<std::uint64_t, std::uint16_t>> scripted;
    std::vector<std::pair<std::uint64_t, Pad>> replayed;
    std::size_t replay_next = 0;
    std::unique_ptr<InputTape> tape = std::make_unique<InputTape>();
    std::uint64_t recorded = 0;
    Pad last_recorded{};

    SocdCleaner socd_p1;
    SocdCleaner socd_p2;

    bool reached_ta = false;

    BootMachine();
    ~BootMachine();

    // Loads game binary/disc/BIOS/flash/VMU, attaches Atomiswave board, wires MMIO/Maple/AICA/RTC,
    // and installs base PVR & VBlank hooks.
    bool init(const MachineConfig& config, Patches& patches, std::unique_ptr<aw::Machine>& board,
              std::optional<std::uint32_t> rtc_seconds, std::uint64_t prior_frames);
    // Compatibility overload supplied by the launcher.
    bool init(const BootOptions& opt, const BootProfile& profile, Patches& patches,
              const GameProfile& game, std::unique_ptr<aw::Machine>& atomiswave,
              std::optional<std::uint32_t> rtc_seconds, std::uint64_t prior_frames);

    void record_input(bool list);
    void restore_input_frame(std::uint64_t prior_frames);
    // Advance board switches exactly once per VBlank, independently of the bus.
    void finish_input_frame(std::uint64_t frame, aw::Machine* board, bool coin1 = false,
                            bool coin2 = false);

    // Flushes audio sink and closes input recording file at end of run.
    void finish_recording(const std::string& recording_path);
    void finish_io(const BootOptions& opt);
};

}  // namespace dream::boot
