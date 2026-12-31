#pragma once

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/ctx.h"

namespace dream::native::system {

// Verified syFbr register-image fragments only, issue timing v1. Both start
// after the translated read of the image pointer from @(0,GBR). A miss does
// not touch CPU or RAM. PREF, callbacks, SQ, final R0 and RTE stay in AOT.
bool try_save_fiber(sh4::Ctx& c, Memory& m) noexcept;
bool try_restore_fiber(sh4::Ctx& c, Memory& m) noexcept;

}  // namespace dream::native::system
