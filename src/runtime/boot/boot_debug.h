#pragma once

#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include "dream/runtime/system.h"

#include "runtime/boot/boot_diagnostics.h"

#ifdef DREAM_DEV_INTERPRETER
#include "dream/runtime/devinterp/replay.h"
#endif

namespace dream::boot {

struct BootOptions;

struct StopRun {
    const char* why;
};

struct SoftReset {};

struct BootDebug {
    std::FILE* hash_file = nullptr;
    std::FILE* log_file = nullptr;
    std::uint64_t hashed_frame = ~0ull;
    bool unmapped_reported = false;
    bool stop_on_unmapped = false;
    int watchdog_tick = -1;
    int sampler_tick = -1;
    std::vector<CpuSample> samples;
#ifdef DREAM_DEV_INTERPRETER
    std::unique_ptr<dream::devinterp::Replay> replay;
#endif

    ~BootDebug();

    // Installs watchdog (frame/time limits, write hash/log, unmapped trap), optional CPU sampler,
    // and environment-variable dev hooks (DREAM_INTERP_*, DREAM_WATCH_WRITE, devinterp replay).
    bool install(dream::System& sys, const BootOptions& opt, std::uint64_t prior_frames,
                 std::uint64_t prior_cycles, bool is_restart);

    // Flushes and closes write-hash/write-log files and prints devinterp replay summary.
    void finish(dream::System& sys, const BootOptions& opt, std::uint64_t prior_frames,
                std::uint64_t prior_cycles);
};

}  // namespace dream::boot
