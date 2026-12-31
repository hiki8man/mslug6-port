#pragma once

#include <cstdint>

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/ctx.h"

namespace dream::native::system {

enum class ScanKind : std::uint8_t { Task02, Task3, Task4 };

// syMng 1.04, issue timing v1. Only bind a verified, fresh entry after its IRQ poll.
// table_base points to group zero for all three variants. The variable-group
// scanner takes its group from R4. A miss leaves the full translated path intact.
bool try_empty_scan(sh4::Ctx& c, Memory& m, std::uint32_t table_base, ScanKind kind) noexcept;

}  // namespace dream::native::system
