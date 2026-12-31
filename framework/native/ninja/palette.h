#pragma once

#include "native/ninja/context.h"

namespace dream::native::ninja {

bool set_palette_bank(sh4::Ctx& c, Memory& m, const timing::Path& path,
                      std::uint32_t current) noexcept;
bool set_palette_bank_ln(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept;

// Prefix only. Leave the original tail branch and hardware mode setter in AOT.
bool palette_bank_num(sh4::Ctx& c, Memory& m, const timing::Path& path,
                      std::uint32_t current) noexcept;
bool prepare_palette_mode(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t mode,
                          std::uint32_t bits) noexcept;

// The halfword variant replaces a loop inside the setter, the word variant
// handles only palette destinations in the SDK's general word-copy function.
bool upload_palette16(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept;
bool upload_palette32(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept;

}  // namespace dream::native::ninja
