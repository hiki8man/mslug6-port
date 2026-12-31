#pragma once

#include "native/ninja/draw.h"

namespace dream::native::ninja {

// Optional fp0 child entry after StartVertex has committed the header.
// R4 is the reversed projection buffer, R5 the original vertex count and R6
// the first vertex SQ cursor. Only an entirely rejected strip returns true.
// With tracing enabled, predict mixed output before AOT emits the real stores.
bool clip_3d(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t screen, Strip format,
             Fallback* reason = nullptr) noexcept;

}  // namespace dream::native::ninja
