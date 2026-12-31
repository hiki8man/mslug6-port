#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <span>

#include "dream/runtime/memory.h"

namespace dream::pvr {

// Registered with a verified initialization interface. Offsets are guest bytes.
// Zero distance requires an explicitly supplied configuration address.
struct VertexLayoutSpec {
    std::uint32_t config_size = 0x1f8;
    std::uint32_t descriptor_offset = 0x24;
    std::uint32_t config_from_descriptor = 32;
};

struct VertexLayout {
    std::uint32_t offset;
    std::uint32_t bytes;
    std::uint32_t descriptor;

    // Caller must first check that reading the config itself is safe. Never
    // chase guest pointers or touch the backing store, which may be protected.
    static std::optional<VertexLayout> inspect(std::span<const std::uint8_t> ram,
                                               std::uint32_t config,
                                               VertexLayoutSpec spec = {}) noexcept;
};

inline std::optional<VertexLayout> VertexLayout::inspect(std::span<const std::uint8_t> ram,
                                                         std::uint32_t config,
                                                         VertexLayoutSpec spec) noexcept {
    using Word = std::uint32_t;
    constexpr Word mask = 0x00ffffff;
    const auto valid = [&](Word address, Word length) {
        const Word start = address & mask;
        return Memory::is_fast_ram(address) && !(address & 3) && length != 0 &&
               length <= mask + 1 - start && start + length <= ram.size();
    };
    const Word field = spec.descriptor_offset;
    // From the descriptor pointer through the five list percentages.
    constexpr Word required = 56;
    if (!valid(config, spec.config_size) || (spec.config_size & 3) || (field & 3) || field < 8 ||
        field > spec.config_size || spec.config_size - field < required)
        return std::nullopt;
    const Word start = config & mask;
    const auto read = [&](Word pos) {
        Word value;
        std::memcpy(&value, ram.data() + start + pos, sizeof(value));
        return value;
    };
    // The verified profile has one shared pass, two configured banks and a
    // direct opaque list. Texture DMA waiting is independent of this layout.
    constexpr Word two_v = 0x10, async_texture_dma = 0x100000;
    if (read(0) != spec.config_size || (read(4) & ~async_texture_dma) != two_v ||
        read(field + 4) != 2 || read(field + 16) != 1 || read(field + 20) != 0 ||
        read(field + 24) != 0 || read(field + 28) != 0 || read(field + 32) != 0)
        return std::nullopt;

    const Word descriptor = read(field);
    const Word buffer = read(field + 8);
    const Word length = read(field + 12);
    constexpr Word descriptor_size = 32;
    if (!valid(descriptor, descriptor_size) || !valid(buffer, length) || ((buffer | length) & 31))
        return std::nullopt;
    const Word desc = descriptor & mask;
    const Word base = buffer & mask;
    if ((spec.config_from_descriptor &&
         (desc > start || start - desc != spec.config_from_descriptor)) ||
        (desc < start + spec.config_size && start < desc + descriptor_size) ||
        (base < start + spec.config_size && start < base + length) ||
        (base < desc + descriptor_size && desc < base + length))
        return std::nullopt;

    // Sum non-negative binary32 percentages in fixed point without executing
    // host FP instructions in the guest's rounding mode. The direct list has
    // no RAM allocation. Allow minor rounding in the other four percentages.
    if (read(field + 36) != 0)
        return std::nullopt;
    Word sum = 0;
    for (Word i = 1; i < 5; ++i) {
        const Word bits = read(field + 36 + i * 4);
        if (!bits)
            continue;
        if (bits > 0x42c80000)  // 100.0f, also excludes negative and non-finite values
            return std::nullopt;
        const Word shift = (127 + 23 - 16) - (bits >> 23);
        if (shift >= 24)
            return std::nullopt;
        sum += ((bits & 0x7fffff) | 0x800000) >> shift;
    }
    constexpr Word total = 100u << 16;
    if (sum < total - 8 || sum > total + 8)
        return std::nullopt;
    return VertexLayout{base, length, desc};
}
}  // namespace dream::pvr
