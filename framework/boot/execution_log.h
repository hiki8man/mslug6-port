#pragma once

#include <cstdint>
#include <fstream>

namespace dream::boot {
struct BootMachine;
struct BootOptions;
struct BootProfile;

// Observers of a single boot. No emulated memory flags or save state are consumed.
class ExecutionLog {
public:
    bool attach(BootMachine& machine, const BootProfile& profile, const BootOptions& opt,
                std::uint64_t prior_frames, std::uint64_t prior_cycles, bool restart);
    bool finish();
    ~ExecutionLog();

private:
    BootMachine* machine_ = nullptr;
    std::uint64_t prior_ = 0;
    std::uint64_t draws_ = 0, samples_ = 0, ta_ = 0, pcm_ = 0;
    std::ofstream trace_;
    void frame(std::uint64_t cycles);
};
}  // namespace dream::boot
