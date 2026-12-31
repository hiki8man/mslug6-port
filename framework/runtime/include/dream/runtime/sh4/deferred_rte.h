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
// A verified scheduler may execute an entire self-yield at the continuation
// instead of entering translated code. A miss must leave the guest unchanged.
// Keep DeferredRte and its original setter ABI stable for existing adapters.
using DeferredIdle = bool (*)(void*, Ctx&, Memory&, std::uint32_t stop_pr, bool dispatch_observed);
void set_deferred_rte_with_idle(DeferredRte config, DeferredIdle idle) noexcept;
// A later registration on the same execution thread takes precedence.
void clear_deferred_rte(void* owner) noexcept;
bool deferred_rte_same_gbr(const Ctx& c) noexcept;
bool deferred_rte_pending(const Ctx& c) noexcept;

}  // namespace sh4
}  // namespace dream
