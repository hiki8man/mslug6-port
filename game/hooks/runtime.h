#pragma once

#include <cstdint>

// Handwritten entry points invoked by the translated program.
namespace dream {
class Memory;
namespace sh4 {
struct Ctx;
}
}  // namespace dream

namespace dream::boot {

void apply_mslug6_credit_rules(Memory& memory);
bool mslug6_move_single_credit_counter(Memory& memory);

std::uint32_t mslug6_opening_fade_colour() noexcept;
std::uint32_t mslug6_rush_gauge_colour(std::uint32_t colour) noexcept;
bool mslug6_skip_gameplay_overscan(Memory& memory);
std::uint32_t mslug6_overscan_hud_row_offset() noexcept;
void set_warning_countdown(bool active);
void preload_section_112(sh4::Ctx& c, Memory& memory);
bool reuse_section_112(sh4::Ctx& c, Memory& memory);
void cancel_section_112_preload(sh4::Ctx& c, Memory& memory);

}  // namespace dream::boot
