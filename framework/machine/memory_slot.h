#pragma once

#include <array>
#include <cstdint>
#include <stdexcept>

#include "dream/runtime/checkpoint.h"

namespace dream::aw {
class Machine;
}

namespace dream::boot {

struct BootMachine;
struct GameProfile;
class Patches;

// Re-bind restore actions on each boot. Only image() may leave the guest thread.
// A continuation after a task switch can differ from the emulated PC.
class MemorySlot {
public:
    enum class Layout { Local, Netplay };
    struct InvalidResume : std::runtime_error {
        explicit InvalidResume(std::uint32_t address)
            : std::runtime_error("unavailable slot continuation"), pc(address) {}
        std::uint32_t pc;
    };

    using CaptureState = void (*)(Checkpoint&);
    MemorySlot(BootMachine& machine, aw::Machine& board, Patches& patches, CaptureState capture,
               std::uint32_t next_pc, Checkpoint::Image source = {},
               Checkpoint::Scope scope = Checkpoint::Scope::Full, Layout layout = Layout::Local);
    MemorySlot(BootMachine& machine, aw::Machine& board, Patches& patches, const GameProfile& game,
               std::uint32_t next_pc, Checkpoint::Image source = {},
               Checkpoint::Scope scope = Checkpoint::Scope::Full, Layout layout = Layout::Local);
    Checkpoint::Image image() const { return state_.image(); }
    // Offsets in a freshly captured Devices image. Never part of the byte stream.
    std::array<std::size_t, 2> button_offsets() const { return button_offsets_; }
    static std::uint64_t identity(const GameProfile& game);
    void restore(std::uint32_t& next_pc) const;

private:
    Checkpoint state_;
    std::uint32_t next_pc_;
    std::array<std::size_t, 2> button_offsets_{};
};

}  // namespace dream::boot
