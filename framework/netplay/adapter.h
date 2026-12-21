#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "dream/runtime/menu_option.h"
#include "netplay/compatibility.h"

namespace dream::netplay {
// Protocol 2 sends these values when peers agree on a confirmed boundary.
// Both starts suspend prediction and runahead during the load. The game
// selects whether to resume remote input prediction after the matching End.
enum class Load : std::uint8_t { None = 0, Begin = 1, BeginNoPrediction = 2, End = 3 };

// Protocol 2 has two 32-bit game values. Their wire order and semantics belong
// to the port's rules revision. Keep all descriptors alive for the session.
using RuleValues = std::array<std::uint32_t, 2>;
struct RoomRule {
    const char* key;    // Command-line name without "--", also used in diagnostics.
    const char* label;  // Translation key registered by the game.
    MenuOption option;
};
using RuleList = std::span<const RoomRule>;

struct Adapter {
    Load (*take_load)() = nullptr;
    // The game must verify both the translated resume label and the calling context.
    bool (*safe_pause)(std::uint32_t pc, std::uint32_t pr) noexcept = nullptr;
    std::span<const std::string_view> enabled_patches{};
    Compatibility compatibility{};
    // SPG latches VBlankOut 0 before the first wrap. The driver needs that
    // preceding latch as its initial rollback snapshot.
    static constexpr unsigned earliest_step = 1;
    unsigned first_step = earliest_step;
    bool crop_enabled = false;
    RuleList rules{};
    // Called once on the guest thread before a negotiated cold boot.
    void (*set_rules)(const RuleValues&) = nullptr;
    // Local verification and loopback may exercise a later point in the game.
    unsigned verification_step = 0;
    unsigned local_start() const { return verification_step ? verification_step : first_step; }
};
}  // namespace dream::netplay
