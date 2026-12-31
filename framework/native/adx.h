#pragma once

#include "native/audio.h"

namespace dream::native::audio {

// Register layouts of the three single-precision loops in the ADX decoder.
enum class AdxChannel : std::uint8_t { Mono, Left, Right };

struct AdxTables {
    std::uint32_t high, low;  // guest addresses of 256 binary32 entries each
};

// Bind immediately before the loop label, after the translated header check
// and scale setup. A hit continues at the original loop exit. Back edges and
// interrupt resumes must still go to the unmodified translated loop label.
// Path = {one pair including the delay slot, extra cost on a taken branch}.
// A miss leaves guest state unchanged.
bool decode_adx_block(sh4::Ctx& c, Memory& m, AdxChannel channel, AdxTables tables,
                      const timing::Path& path, Fallback* reason = nullptr) noexcept;

}  // namespace dream::native::audio
