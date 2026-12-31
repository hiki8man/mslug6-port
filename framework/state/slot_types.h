#pragma once

#include "dream/runtime/checkpoint.h"

namespace dream::boot {

// Immutable checkpoint payloads cross the video and storage worker boundaries.
using SlotBytes = Checkpoint::Buffer;
using SlotData = Checkpoint::Image;

inline constexpr unsigned kSlotCount = 9;
constexpr bool valid_slot(unsigned number) {
    return number >= 1 && number <= kSlotCount;
}

}  // namespace dream::boot
