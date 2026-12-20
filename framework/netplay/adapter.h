#pragma once
#include <cstdint>

namespace dream {
class System;
namespace netplay {
enum class Load : std::uint8_t { None, Begin, Title, End };
struct Adapter {
    Load (*take_load)() = nullptr;
    void (*difficulty)(System&, unsigned) = nullptr;
    // The game must verify both the translated resume label and the calling context.
    bool (*safe_pause)(std::uint32_t pc, std::uint32_t pr) noexcept = nullptr;
};
}  // namespace netplay
}  // namespace dream
