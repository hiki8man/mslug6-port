#include "native/system/return_path.h"

#include "dream/runtime/memory.h"
#include "dream/runtime/sdk.h"
#include "dream/runtime/sh4/deferred_rte.h"

#include "native/system/idle.h"

namespace dream::native::system {
namespace {

struct Binding {
    ReturnPath path;
    ReturnCounts* counts;
    IdlePath idle;
};
thread_local Binding binding{};

bool valid_code(std::uint32_t pc) noexcept {
    return (pc & 1u) == 0 && Memory::is_fast_ram(pc);
}

ReturnFallback check(const ReturnPath& path, const sh4::Ctx& c, Memory& m,
                     std::uint32_t entry_sp) noexcept {
    if (!sdk::enabled(sdk::Module::System))
        return ReturnFallback::Disabled;
    if (c.pc != path.rte_pc || c.spc != path.yield_resume || c.pr != path.yield_resume)
        return ReturnFallback::Continuation;
    if (!c.gbr || !sh4::deferred_rte_same_gbr(c))
        return ReturnFallback::Context;

    // A 24-byte frame, with both saved return addresses still on this task's
    // stack. Never issue a speculative bus read or wrap at a RAM mirror edge.
    constexpr unsigned frame = 24;
    const auto sp = c.r[15];
    if ((sp & 3u) || !m.stable_poll_address(sp, frame) || sp + frame != entry_sp)
        return ReturnFallback::Stack;
    if (m.read32(sp + 4) != path.caller_resume || m.read32(sp + 20) != path.entry_pc)
        return ReturnFallback::SavedReturn;
    return ReturnFallback::None;
}

bool guard(void* owner, const sh4::Ctx& c, Memory& m, std::uint32_t entry_sp) noexcept {
    const auto& b = *static_cast<const Binding*>(owner);
    const auto reason = check(b.path, c, m, entry_sp);
    if (b.counts)
        ++b.counts->values[static_cast<std::size_t>(reason)];
    // Only replace host exception unwinding. The runtime still performs the
    // RTE, restores SR and resumes at SPC with the original deadline and clock.
    return sdk::record(sdk::Module::System, reason == ReturnFallback::None);
}

bool dispatch_idle(void* owner, sh4::Ctx& c, Memory& m, std::uint32_t stop_pr, bool observed) {
    auto& b = *static_cast<const Binding*>(owner);
    return try_idle_dispatch(b.path, b.idle, c, m, stop_pr, observed);
}

}  // namespace

bool register_return_path(const ReturnPath& path, ReturnCounts* counts) noexcept {
    return register_idle_path(path, {}, counts);
}

bool register_idle_path(const ReturnPath& path, const IdlePath& idle,
                        ReturnCounts* counts) noexcept {
    if (!valid_code(path.entry_pc) || !valid_code(path.rte_pc) || !valid_code(path.yield_resume) ||
        !valid_code(path.caller_resume)) {
        unregister_return_path();
        return false;
    }
    binding = {path, counts, idle};
    sh4::set_deferred_rte_with_idle({path.entry_pc, guard, &binding},
                                    idle.table_base ? dispatch_idle : nullptr);
    return true;
}

void unregister_return_path() noexcept {
    sh4::clear_deferred_rte(&binding);
    binding = {};
}

void rebind_on_restore(Checkpoint& slot, const ReturnPath& path, ReturnCounts* counts) {
    slot.on_restore([path, counts] { register_return_path(path, counts); });
}

void rebind_idle_on_restore(Checkpoint& slot, const ReturnPath& path, const IdlePath& idle,
                            ReturnCounts* counts) {
    slot.on_restore([path, idle, counts] { register_idle_path(path, idle, counts); });
}

}  // namespace dream::native::system
