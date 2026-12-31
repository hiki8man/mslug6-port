#pragma once

#include "dream/runtime/sh4/ctx.h"

#include "native/system/return_path.h"

namespace dream {
class Memory;
}

namespace dream::native::system {

// Called by the registered dispatcher at entry_pc, before the AOT poll.
// On success c.pc is the RTE continuation. The ordinary dispatcher still
// handles the next poll and every event that could interrupt a partial loop.
bool try_idle_dispatch(const ReturnPath& path, const IdlePath& idle, sh4::Ctx& c, Memory& m,
                       std::uint32_t stop_pr, bool dispatch_observed);

}  // namespace dream::native::system
