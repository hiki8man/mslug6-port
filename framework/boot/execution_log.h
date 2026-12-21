#pragma once

#include <cstdint>
#include <fstream>
#include <unordered_set>

#include "dream/runtime/memory.h"

namespace dream::boot {
struct BootMachine;
struct BootOptions;
struct BootProfile;

// Observers of a single boot. No emulated memory flags or save state are consumed.
class ExecutionLog
#ifdef DREAM_DEV_INTERPRETER
    final : public Memory::ExecutionObserver
#endif
{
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
#ifdef DREAM_DEV_INTERPRETER
    void code(std::uint32_t pc, std::uint32_t end, bool interpreted) override;
    void transfer(std::uint32_t from, std::uint32_t to, char kind) override;
    void event(unsigned index, std::uint32_t a, std::uint32_t b);
    std::uint32_t link_ = 0;
    std::unordered_set<std::uint64_t> seen_[10];
    std::ofstream coverage_;
#endif
};
}  // namespace dream::boot
