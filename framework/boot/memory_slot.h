#pragma once

#include <cstdint>

#include "dream/runtime/checkpoint.h"

namespace dream::aw {
class Machine;
}

namespace dream::boot {

struct BootMachine;
struct GameProfile;
class Patches;

// Valid only for the originating boot and dispatch loop. The emulated program
// counter alone is insufficient after a task switch or a return through PR.
class MemorySlot {
public:
    MemorySlot(BootMachine& machine, aw::Machine& board, Patches& patches, const GameProfile& game,
               std::uint32_t next_pc);
    void restore(std::uint32_t& next_pc) const;

private:
    Checkpoint state_;
    std::uint32_t next_pc_;
};

}  // namespace dream::boot
