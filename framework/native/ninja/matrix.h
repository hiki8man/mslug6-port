#pragma once

#include "native/ninja/context.h"

namespace dream::native::ninja {

// Bind only the known single-precision, single-word-transfer specialization.
// The register matrix lives in XF. Non-null r4 selects a guest RAM matrix.
bool calc_point(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept;
bool unit_matrix(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t identity) noexcept;
bool push_matrix_ex(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept;
bool pop_matrix_ex(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept;

}  // namespace dream::native::ninja
