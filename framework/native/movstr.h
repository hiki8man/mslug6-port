#pragma once

#include <cstdint>

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/ctx.h"

namespace dream::native {

// SHC descending word copy, issue timing v1. Bind only a verified normal entry.
// R0 = byte count, R1 = destination, R2 = source. The adapter supplies the guest
// jump table immediately following the RTS delay slot and the entry's word parity.
// On a miss the translated body must run from the beginning.
bool try_movstr(sh4::Ctx& c, Memory& m, std::uint32_t table, bool odd) noexcept;

}  // namespace dream::native
