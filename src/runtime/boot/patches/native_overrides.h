#pragma once

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/ctx.h"

namespace dream::boot {

void set_native_overrides_enabled(bool enabled) noexcept;
bool native_overrides_enabled() noexcept;

// Toggleable native C++ replacements for hot SH-4 compiler runtime helpers (Hitachi SHC ABI:
// dividend in r1, divisor in r0, result in r0). Return true when handled natively, or false to
// fall through to the original translated SH-4 body (e.g. when disabled or on divide-by-zero).
bool native_sdivsi3(dream::sh4::Ctx& c, dream::Memory& m) noexcept;
bool native_udivsi3(dream::sh4::Ctx& c, dream::Memory& m) noexcept;
bool native_smodsi3(dream::sh4::Ctx& c, dream::Memory& m) noexcept;
bool native_umodsi3(dream::sh4::Ctx& c, dream::Memory& m) noexcept;

}  // namespace dream::boot
