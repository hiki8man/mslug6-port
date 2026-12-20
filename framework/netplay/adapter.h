#pragma once
#include <cstdint>
#include <span>
#include <string_view>

#include "netplay/compatibility.h"

namespace dream {
namespace netplay {
enum class Load : std::uint8_t { None, Begin, Title, End };
struct Adapter {
    Load (*take_load)() = nullptr;
    // Called on the guest thread before cold boot. Level zero selects an unmodified replay.
    void (*set_rules)(unsigned difficulty, bool blood) = nullptr;
    // The game must verify both the translated resume label and the calling context.
    bool (*safe_pause)(std::uint32_t pc, std::uint32_t pr) noexcept = nullptr;
    std::span<const std::string_view> enabled_patches{};
    Compatibility compatibility{};
};
}  // namespace netplay
}  // namespace dream
