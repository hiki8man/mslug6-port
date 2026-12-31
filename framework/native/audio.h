#pragma once

#include <cstdint>

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/ctx.h"

#include "native/timing.h"

namespace dream::native::audio {

enum class Fallback : std::uint8_t {
    None,
    Disabled,
    Budget,
    Tracing,
    Arguments,
    Uninitialized,
    Full,
    Count
};

// Whole leaf function. Read the playback handle's signed status byte (r4 + 1)
// into r0 in the return delay slot. No other registers change.
bool adxt_get_stat(sh4::Ctx& c, Memory& m, const timing::Path& path,
                   Fallback* reason = nullptr) noexcept;

// Whole stream status queries. For a non-null stream in r4, return the
// normalized flag from byte 1 in both r0 and r4, clear T and retain the
// saved PR word at sp-4. The null-handle error path belongs to AOT.
bool stream_flag_01(sh4::Ctx& c, Memory& m, const timing::Path& path,
                    Fallback* reason = nullptr) noexcept;
bool stream_flag_02(sh4::Ctx& c, Memory& m, const timing::Path& path,
                    Fallback* reason = nullptr) noexcept;

struct CommandBinding {
    std::uint32_t state_ptr;   // RAM word holding the address of the sound work area
    std::uint32_t copy_entry;  // guest subroutine used to copy the 20-byte command
};

// Entry prefix only, never a whole function override. Bind on ordinary entry
// and exclude all internal resumptions. On success resume immediately before the
// translated copy call's original charge. Keep its delay slot, the original timer
// read, count update, mask restore and all following code. A miss changes nothing.
bool prepare_command(sh4::Ctx& c, Memory& m, CommandBinding binding, const timing::Path& path,
                     Fallback* reason = nullptr) noexcept;

}  // namespace dream::native::audio
