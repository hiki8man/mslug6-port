#pragma once

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/ctx.h"

namespace dream::mslug6::native {

// Native C++ reimplementations are enabled by default. Call set_enabled(false) (e.g. via
// --no-native) to fall back to the statically recompiled SH-4 code for A/B benchmarking or
// verification.
void set_enabled(bool enabled) noexcept;
bool is_enabled() noexcept;

#define NATIVE_OVERRIDE(addr, name) bool name(dream::sh4::Ctx& c, dream::Memory& m) noexcept;
#include "overrides.def"
#undef NATIVE_OVERRIDE

}  // namespace dream::mslug6::native
