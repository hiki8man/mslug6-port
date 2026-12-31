#pragma once

#include "native/system/scan.h"

namespace dream::native::system {

enum class ScanStep : std::uint8_t { Fallback, Callback, Done, Prefix };

// syMng 1.04. Run from the polled loop head to a callback, the epilogue or a
// later loop head before a deadline. Prefix and Fallback both fall through
// to the original loop body. Only Fallback leaves the input state untouched.
ScanStep try_scan_slots(sh4::Ctx& c, Memory& m, std::uint32_t table_base, ScanKind kind) noexcept;

// Stop immediately before the translated timer call. Includes its cycle
// charge but leaves the call, its delay slot and the switch in guest code.
bool try_prepare_yield(sh4::Ctx& c, Memory& m, std::uint32_t current_task, std::uint32_t stamps,
                       std::uint32_t timer_pc) noexcept;

}  // namespace dream::native::system
