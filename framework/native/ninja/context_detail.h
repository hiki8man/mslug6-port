#pragma once

#include "dream/runtime/mem/dc_memory.h"

#include "native/sdk.h"
#include "native/timing.h"

namespace dream::native::ninja::detail {

inline bool ready(const Memory& m) noexcept {
    if (!sdk::enabled(sdk::Module::Ninja) || m.journaling || m.hash_writes)
        return false;
    const auto* dc = dynamic_cast<const mem::DcMemory*>(&m);
    return dc && !dc->tracing_writes();
}

// The guest can address RAM through several mirrors. Avoid spanning the end of
// a mirror, touching MMIO, or triggering an unaligned access on the native path.
inline bool words(const Memory& m, std::uint32_t address, unsigned bytes = 4) noexcept {
    return !(address & 3u) && bytes && bytes <= mem::DcMemory::kRamSize &&
           m.stable_poll_address(address, bytes);
}

}  // namespace dream::native::ninja::detail
