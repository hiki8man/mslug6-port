#pragma once

#include <cstdint>

// Shared by the translated program and its handwritten hook implementations.
// Keep these declarations independent of the launcher and window backend.
namespace dream {
class Memory;
namespace sh4 {
struct Ctx;
}
}  // namespace dream

namespace dream::mslug6::settings {

void apply_credit_rules(Memory& memory);
bool move_single_credit_counter(Memory& memory);

}  // namespace dream::mslug6::settings

namespace dream::mslug6::patches {

std::uint32_t opening_fade_colour() noexcept;
std::uint32_t rush_gauge_colour(std::uint32_t colour) noexcept;
bool skip_gameplay_overscan(Memory& memory);
std::uint32_t overscan_hud_row_offset() noexcept;
void set_warning_countdown(bool active);
bool start_late_render(const sh4::Ctx& c, Memory& memory);
void preload_map_resources(sh4::Ctx& c, Memory& memory);
bool reuse_map_resources(sh4::Ctx& c, Memory& memory);
void before_partition_open(sh4::Ctx& c, Memory& memory);
void remember_map_partition(const sh4::Ctx& c, Memory& memory);

}  // namespace dream::mslug6::patches
