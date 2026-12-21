#include "boot/execution_log.h"

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <utility>

#include "boot/boot_machine.h"
#include "boot/boot_profile.h"

namespace dream::boot {
namespace {
// Four independent lanes keep a full RAM scan off the serial multiply path.
// These are diagnostic fingerprints, never part of the network protocol.
using U64 = std::uint64_t;
constexpr U64 mix(U64 h, U64 v) {
    return (h ^ v) * 1099511628211ull;
}

U64 fingerprint(const void* ptr, std::size_t n) {
    const auto* p = static_cast<const std::uint8_t*>(ptr);
    U64 lane[4] = {n, 1, 2, 3};
    while (n >= sizeof lane) {
        U64 words[4];
        std::memcpy(words, p, sizeof words);
        for (unsigned k = 0; k < 4; ++k) lane[k] = mix(lane[k], words[k]);
        p += sizeof lane;
        n -= sizeof lane;
    }
    auto h = mix(mix(mix(lane[0], lane[1]), lane[2]), lane[3]);
    for (std::size_t k = 0; k < n; ++k) h = mix(h, p[k]);
    return h;
}
}  // namespace

bool ExecutionLog::attach(BootMachine& machine, [[maybe_unused]] const BootProfile& profile,
                          const BootOptions& opt, U64 prior_frames, U64 prior_cycles,
                          bool restart) {
    machine_ = &machine;
    prior_ = prior_frames;
    const auto mode = restart ? std::ios::app : std::ios::trunc;
    if (opt.frame_trace.empty())
        return true;
    trace_.open(opt.frame_trace, mode);
    if (!trace_)
        return false;
    if (!restart)
        trace_ << "frame,cycles,pc,cpu,irq,ram,vram,aram,arm,pvr,draws,ta,samples,pcm\n";
    auto& pvr = machine.pvr.on_render;
    pvr = [this, previous = std::move(pvr)](const auto& words) {
        ++draws_;
        ta_ = mix(ta_, fingerprint(words.data(), words.size() * sizeof(std::uint32_t)));
        // Register values may change again before scanout.
        ta_ = mix(ta_, fingerprint(machine_->pvr.reg_block(), 0x2000));
        if (previous)
            previous(words);
    };
    auto& audio = machine.aica.on_sample;
    audio = [this, previous = std::move(audio)](std::int16_t l, std::int16_t r) {
        ++samples_;
        pcm_ = mix(pcm_, static_cast<std::uint16_t>(l) | (static_cast<std::uint32_t>(r) << 16));
        if (previous)
            previous(l, r);
    };
    auto& vblank = machine.sys.spg.on_vblank_out;
    vblank = [this, previous = std::move(vblank), first = opt.trace_from, prior_cycles] {
        if (previous)
            previous();
        if (prior_ + machine_->sys.spg.frames() >= first)
            frame(prior_cycles + machine_->sys.ctx.cycles);
        draws_ = samples_ = ta_ = pcm_ = 0;
    };
    return true;
}

void ExecutionLog::frame(U64 cycles) {
    auto& sys = machine_->sys;
    auto& mem = sys.memory;
    auto& arm = machine_->aica.arm;
    const auto& h = sys.holly;
    const std::uint32_t irq[] = {h.istnrm,  h.istext,  h.isterr,  h.iml2nrm, h.iml2ext, h.iml2err,
                                 h.iml4nrm, h.iml4ext, h.iml4err, h.iml6nrm, h.iml6ext, h.iml6err};
    U64 arm_hash = arm.next_pc();
    for (unsigned i = 0; i < 16; ++i) arm_hash = mix(arm_hash, arm.reg(i));
    trace_ << std::dec << prior_ + sys.spg.frames() << ',' << cycles << ',' << std::hex
           << sys.ctx.pc << ',' << fingerprint(&sys.ctx, offsetof(sh4::Ctx, cycles)) << ','
           << fingerprint(irq, sizeof irq) << ',' << fingerprint(mem.ram(), mem::DcMemory::kRamSize)
           << ',' << fingerprint(mem.vram(), mem::DcMemory::kVramSize) << ','
           << fingerprint(mem.aram(), mem::DcMemory::kAramSize) << ',' << arm_hash << ','
           << fingerprint(machine_->pvr.reg_block(), 0x2000) << ',' << std::dec << draws_ << ','
           << std::hex << ta_ << ',' << std::dec << samples_ << ',' << std::hex << pcm_ << '\n';
}


bool ExecutionLog::finish() {
    if (trace_.is_open())
        trace_.close();
    return !!trace_;
}

ExecutionLog::~ExecutionLog() = default;

}  // namespace dream::boot
