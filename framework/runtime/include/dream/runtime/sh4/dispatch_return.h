#pragma once

#include "dream/runtime/sh4/abi.h"

namespace dream::sh4 {

// Optional second entry for translated code reached from the outer dispatcher.
// A zero resume_pc denotes a call. Propagate true immediately through *every*
// participating caller. The dispatcher then continues at c.pc instead of PR.
// Ordinary calls, old translations and callbacks keep the throwing ABI.
using DispatchFn = bool (*)(Ctx&, Memory&, std::uint32_t resume_pc);
struct DispatchEntry {
    GuestFn fn;
    ResumeFn resume;
    DispatchFn dispatch;
};

void register_dispatch_entries(const DispatchEntry* entries, std::size_t count);
[[nodiscard]] bool dispatch_call(Ctx& c, Memory& m, GuestFn fn);
[[nodiscard]] bool dispatch_call(Ctx& c, Memory& m, std::uint32_t target);
[[nodiscard]] bool dispatch_poll(Ctx& c, Memory& m);
[[nodiscard]] bool dispatch_rte(Ctx& c, Memory& m);

}  // namespace dream::sh4
