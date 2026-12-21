#pragma once
#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include "dream/runtime/menu_option.h"
#include "netplay/compatibility.h"

namespace dream::netplay {
enum class Load : std::uint8_t { None, Begin, Title, End };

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
    unsigned first_step = 1600;
    bool crop_448p = false;
    RuleList rules{};
    // Called once on the guest thread before a negotiated cold boot.
    void (*set_rules)(const RuleValues&) = nullptr;
};
}  // namespace dream::netplay
