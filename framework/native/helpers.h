#pragma once

#include <cstdint>

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/ctx.h"

namespace dream::native {

// The adapter decides which guest entry points match these ABIs and cycle costs.
// A false result leaves guest state untouched for the translated fallback.
void set_enabled(bool enabled) noexcept;
bool is_enabled() noexcept;

// SHC integer helpers and reverse word copies.
bool sdivsi3(sh4::Ctx& c, Memory& m) noexcept;
bool udivsi3(sh4::Ctx& c, Memory& m) noexcept;
bool smodsi3(sh4::Ctx& c, Memory& m) noexcept;
bool umodsi3(sh4::Ctx& c, Memory& m) noexcept;
bool movstr_si_even(sh4::Ctx& c, Memory& m) noexcept;
bool movstr_si_odd(sh4::Ctx& c, Memory& m) noexcept;

bool set_imask(sh4::Ctx& c, Memory& m) noexcept;
bool deref_u32(sh4::Ctx& c, Memory& m) noexcept;

// Guest r4 points to the buffer, low 16 bits of r5 give the byte count.
// table is the guest address of a 256-entry lookup table, supplied by the adapter.
bool aw_crc32(sh4::Ctx& c, Memory& m, std::uint32_t table) noexcept;

}  // namespace dream::native
