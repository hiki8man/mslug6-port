#pragma once

#include <cstdint>

#include "dream/runtime/checkpoint.h"

#include "native/sdk.h"

namespace dream::native::system {

struct IdleCounts {
    std::uint64_t attempts = 0, batches = 0, rounds = 0, cycles = 0;
};

// Optional syMng 1.04 task 4 dispatcher. Register only after matching the
// loop, timer, yield and full SQ context switch in the same translation.
// Set deref_cycles to 2 for native deref_u32, 3 for its AOT counterpart.
struct IdlePath {
    std::uint32_t table_base = 0;
    std::uint32_t current_task = 0;
    std::uint32_t task_handles = 0;
    std::uint32_t switch_callback = 0;
    std::uint32_t active_handle = 0;
    std::uint32_t saved_sr = 0;  // saved handle follows at +4
    unsigned deref_cycles = 0;
    IdleCounts* counts = nullptr;  // borrowed as for ReturnCounts
    // Only authorize this if hooks and slice readiness depend exclusively
    // on scheduled events. By default every dispatch remains observable.
    bool merge_dispatch = false;
};

// syMng 1.04 cooperative yield. Bind only a verified translation where all
// three calls propagate deferred_rte_pending(c) before executing guest code.
struct ReturnPath {
    std::uint32_t entry_pc;       // dispatcher continuation after the outer call
    std::uint32_t rte_pc;         // task restore's RTE
    std::uint32_t yield_resume;   // restored SPC and PR
    std::uint32_t caller_resume;  // return address saved by the inner call
};
static_assert(sizeof(ReturnPath) == 4 * sizeof(std::uint32_t));

// Attempts count guard invocations, excluding real exceptions and dispatches
// that never entered the configured continuation. None means the guard passed.
enum class ReturnFallback : std::uint8_t {
    None,
    Disabled,
    Continuation,
    Context,
    Stack,
    SavedReturn,
    Count
};
using ReturnCounts = sdk::Counts<ReturnFallback>;

// One active path per execution thread. Register between dispatches and rebind
// after checkpoint restore. The path is copied. Optional counters are borrowed
// until the next registration or unregister, and never enter a guest snapshot.
bool register_return_path(const ReturnPath& path, ReturnCounts* counts = nullptr) noexcept;
// Keep the original four-word ReturnPath ABI even for precompiled adapters.
// The extended registration installs the return guard and the idle loop together.
bool register_idle_path(const ReturnPath& path, const IdlePath& idle,
                        ReturnCounts* counts = nullptr) noexcept;
void unregister_return_path() noexcept;

// Call from the adapter's capture_state, after capture_dispatch. A suspended
// dispatcher (e.g. on a fiber) can resume without re-entering run_guest.
// The optional counter must outlive the restore action as well as the binding.
void rebind_on_restore(Checkpoint& slot, const ReturnPath& path, ReturnCounts* counts = nullptr);
void rebind_idle_on_restore(Checkpoint& slot, const ReturnPath& path, const IdlePath& idle,
                            ReturnCounts* counts = nullptr);

}  // namespace dream::native::system
