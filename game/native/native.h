#pragma once

#include "native/helpers.h"

namespace dream::mslug6::native {

// One --no-native switch covers both shared helpers and game-specific code.
using ::dream::native::is_enabled;
using ::dream::native::set_enabled;

#define NATIVE_OVERRIDE(addr, name) bool name(dream::sh4::Ctx& c, dream::Memory& m) noexcept;
#include "overrides.def"
#undef NATIVE_OVERRIDE

}  // namespace dream::mslug6::native
