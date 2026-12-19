#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace dream::boot {

// Compare P0, P1 and P2 aliases in the segment used to link this image.
// Preserve the physical address bits so a non-RAM target cannot become a seed.
constexpr std::uint32_t image_address(std::uint32_t addr, std::uint32_t base) {
    return (addr & 0x1FFFFFFFu) | (base & 0xE0000000u);
}

inline std::optional<std::uint32_t> discovery_entry(std::uint32_t target, std::uint32_t base,
                                                    std::size_t size,
                                                    std::span<const std::uint32_t> known) {
    const auto link = image_address(target, base);
    if ((link & 1u) || link < base || link - base >= size)
        return {};
    if (std::any_of(known.begin(), known.end(),
                    [=](auto addr) { return image_address(addr, base) == link; }))
        return {};
    return link;
}

}  // namespace dream::boot
