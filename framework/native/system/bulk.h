#pragma once

#include <cstdint>

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/ctx.h"

namespace dream::native::bulk {

// Normal entries only. Units are bytes per element for syMem, bytes for SHC.
// The adapter verifies the emitted body and supplies the jump table for MVN.
enum class Op : std::uint8_t {
    Copy1,
    Copy2,
    Copy4,
    Copy32,
    Set1,
    Set2,
    Set4,
    Set8,
    Set32,
    SlowMvn,
    QuickMvn,
    QuickEven,
    QuickOdd,
    Memcpy,
    Memset,
    Strlen,
    Strncmp,
    Strncpy,
    DiffCount,
    MicroToCount
};

// False leaves all architectural state, including RAM, untouched. Run the
// original translation so that a poll inside the operation can be resumed.
bool try_bulk(sh4::Ctx& c, Memory& m, Op op, std::uint32_t table = 0) noexcept;

}  // namespace dream::native::bulk
