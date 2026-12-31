#pragma once

#include "native/ninja.h"

namespace dream::native::ninja {

// Whole leaf entry. The adapter supplies the guest address of the word containing
// the current context pointer. r4 selects a 12-byte entry in its texture list.
// The straight-line leaf returns 1 in r0. A miss leaves guest state unchanged.
bool set_texture_num(sh4::Ctx& c, Memory& m, std::uint32_t context_ptr, const timing::Path& path,
                     Fallback* reason = nullptr) noexcept;

}  // namespace dream::native::ninja
