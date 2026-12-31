#pragma once

#include "native/ninja/context.h"

namespace dream::native::ninja {

// For the 24-byte texture table with a handle at +12 and its key at +0.
// Table and length are addresses of guest words, never host pointers.
bool find_texture(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t table,
                  std::uint32_t length) noexcept;
bool release_texture(sh4::Ctx& c, Memory& m, const timing::Path& path,
                     std::uint32_t count) noexcept;

// Prefixes only. The translated code retains the epilogue, transfer calls,
// interruptible waits, special formats, and mipmap size calculations.
bool prepare_texture_upload(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept;
bool size_vq(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept;
bool size_palettized(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept;

}  // namespace dream::native::ninja
