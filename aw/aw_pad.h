// Atomiswave control panel on the Maple bus.
//
// The Atomiswave panel identifies itself with the Maple capability word 0xFF663F00 and
// returns six analogue bytes alongside its digital inputs.
//
// The digital word follows MAME's Atomiswave layout. DC A/B/C/X/Y/Z supply arcade buttons
// 1–6. The second d-pad's Up/Down supply Service/Test. The board handles the coin switch.
#pragma once

#include <cstdint>

#include "dream/runtime/maple/maple.h"

namespace dream::aw {

class Pad final : public maple::Device {
public:
    std::uint32_t functions() const noexcept override { return maple::kInput; }

    maple::Reply handle(std::uint8_t command, const std::uint32_t* args, std::size_t nwords,
                        maple::Payload& out) override;

    // Buttons as the panel sees them, active low. The host layer fills this from the keyboard.
    maple::ControllerState state;
    std::uint64_t condition_reads = 0;
};

// DC pad buttons (active low) as the Atomiswave panel's button word (active low).
std::uint16_t dc_to_aw_buttons(std::uint16_t dc) noexcept;

}  // namespace dream::aw
