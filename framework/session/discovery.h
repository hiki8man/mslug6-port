#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

#include "dream/runtime/memory.h"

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
    if (!Memory::is_fast_ram(target) || (link & 1u) || link < base || size < 2 ||
        link - base > size - 2)
        return {};
    if (std::any_of(known.begin(), known.end(),
                    [=](auto addr) { return image_address(addr, base) == link; }))
        return {};
    return link;
}

struct ImageMatch {
    std::size_t offset = 0;
    std::size_t length = 0;
};

// A relocation hint needs a contiguous 32-byte prefix in both buffers. A
// guest PC near the end of RAM can still name a valid two-byte instruction.
inline ImageMatch match_image(std::span<const char> image, std::span<const std::uint8_t> ram) {
    constexpr std::size_t prefix = 32;
    ImageMatch best;
    if (ram.size() < prefix || image.size() < prefix)
        return best;
    for (std::size_t off = 0; off <= image.size() - prefix; off += 2) {
        const auto limit = std::min(image.size() - off, ram.size());
        if (limit <= best.length)
            break;
        if (std::memcmp(image.data() + off, ram.data(), prefix) != 0)
            continue;
        std::size_t len = prefix;
        while (len < limit && image[off + len] == static_cast<char>(ram[len])) ++len;
        if (len > best.length)
            best = {off, len};
    }
    return best;
}

}  // namespace dream::boot
