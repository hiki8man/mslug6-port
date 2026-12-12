#pragma once

#include <cstdint>

namespace dream {
class Memory;

namespace sh4 {
struct Ctx;

// Opt in only for a translated resume entry whose calls all propagate the pending return.
// The guard checks that the RTE restores the expected continuation on that same guest stack.
// A match lets emitted code return to the dispatcher, which resumes the guest at SPC.
struct DeferredRte {
    std::uint32_t entry_pc = 0;
    bool (*guard)(void*, const Ctx&, Memory&, std::uint32_t entry_sp) = nullptr;
    void* patch = nullptr;
};

void set_idle_skip(bool enabled) noexcept;
void set_deferred_rte(DeferredRte config) noexcept;
bool deferred_rte_pending(const Ctx& c) noexcept;

}  // namespace sh4
}  // namespace dream
