#pragma once

#include <cstdint>

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/ctx.h"

#include "native/timing.h"

namespace dream::native::ninja {

enum class Fallback : std::uint8_t {
    None,
    Disabled,
    Arguments,
    Budget,
    Source,
    Destination,
    Tracing,
    Count
};

// Bind after setup and before the first loop label, excluding internal resumptions.
// r0 is the SQ base plus 28 (Ex or polygon) or 32 (HEx), r1 is the vertex count,
// r2 points to packed RAM words, r3 is the continuation flag. A miss leaves guest
// state unchanged. All three formats accept strips of at least three vertices.
// The texture entry names are retained for existing adapters.
//
// On success resume immediately after the last PREF. r0 points to the final slot,
// r1 is zero, r2 is past the input, r3 is the end flag, r4 onward hold the last vertex,
// and T is set. The translated tail still charges its own stores
// and calls the guest list finalizer. Use the strip timing profile. Do not use these as
// whole-function replacements.
bool texture_ex_quad(sh4::Ctx& c, Memory& m, const timing::Path& path,
                     Fallback* reason = nullptr) noexcept;
bool texture_hex_quad(sh4::Ctx& c, Memory& m, const timing::Path& path,
                      Fallback* reason = nullptr) noexcept;
bool polygon_strip(sh4::Ctx& c, Memory& m, const timing::Path& path,
                   Fallback* reason = nullptr) noexcept;

}  // namespace dream::native::ninja
