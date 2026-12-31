#pragma once

#include <chrono>
#include <cstdint>

#include "dream/runtime/sh4/dispatch.h"

namespace dream::boot {
struct BootMachine;
struct BootOptions;
struct GameProfile;

// The guest thread writes the result. The caller reads it after that thread joins.
struct GuestRun {
    sh4::DispatchHook on_dispatch;
    const char* stop = "returned from the entry function";
    bool soft_reset = false;
    int rc = 0;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point end = start;

    void run(BootMachine& machine, std::uint32_t entry, bool interpret_all = false);
    void execute(BootMachine& machine, const BootOptions& opt, std::uint32_t entry);
    double elapsed() const noexcept { return std::chrono::duration<double>(end - start).count(); }
};

void install_capture_tags(BootMachine& machine, const GameProfile& game, const BootOptions& opt);

}  // namespace dream::boot
