#pragma once

#include "native/timing.h"

namespace dream {
class Memory;
}

namespace dream::native::kamui {

// kmyMemCopy, only for a verified whole-function entry with the kamui_copy
// timing profile. Each triple is (setup, loop, return) for widths 8, 4, 2, 1.
// r4 = linear P2 VRAM destination, r5 = RAM source, r6 = byte count.
// A miss leaves all state untouched so AOT retains every interrupt and resume PC.
bool mem_copy(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept;

}  // namespace dream::native::kamui
