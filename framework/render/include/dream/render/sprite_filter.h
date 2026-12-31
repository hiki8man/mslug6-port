#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

#include "dream/render/display_list.h"

namespace dream::render {

enum class SpriteFilter { None, Xbrz, LinearSoftening, LinearJoin };
enum class SpriteFallback {
    None,
    TileLayout,
    QuadGeometry,
    TileRead,
    NoPipeline,
    ImageTooLarge,
    CacheByteLimit,
    CacheEntryLimit,
    StagingAllocation,
    ComputeDescriptor,
    SamplerCreation,
    ImageAllocation,
    SampledDescriptor,
};

struct SpriteCacheStats {
    unsigned level = 0;
    std::size_t start_bytes = 0, bytes = 0, byte_limit = 0;
    std::size_t entries = 0, entry_limit = 0;
    std::uint64_t uploads = 0;
    bool reset_after_limit = false;
};

constexpr std::size_t kMaxSpriteImages = 2048;
constexpr std::size_t sprite_byte_limit(unsigned level) noexcept {
    return (level == 6 ? 64u : 48u) * 1024 * 1024;
}

// One bit per original texel in a 16x16 tile.
using SpriteMask = std::array<std::uint32_t, 8>;

struct SpriteRegion {
    float u0, v0, u1, v1;
    SpriteMask skip_texels{};
};

struct SpriteFallbackDraw {
    std::uint32_t first_vertex, group, tcw;
    SpriteFallback reason;
    std::size_t requested_bytes;
};

struct SpriteScaleResult {
    bool ready = false;
    SpriteFallback fallback = SpriteFallback::None;
    std::size_t requested_bytes = 0;
};

// All bind calls for one source follow its successful scale call before the
// next scale. The source pixels remain available through the last such bind.
struct SpriteCallbacks {
    std::function<SpriteScaleResult(std::uint64_t key, unsigned width, unsigned height,
                                    std::span<const std::uint32_t> pixels)>
        scale;
    std::function<void(std::uint32_t vertex, std::uint64_t key, const SpriteRegion&)> bind;
    std::function<void(const SpriteFallbackDraw&)> fallback;
};

// A game registers a static layout along with its draw tags. The assembler
// supplies RGBA images and one 16x16 region per tagged quad in screen order.
// Adaptive scales are 2..6 for xBRZ and 2 or 4 for softening. Returning 0
// opts out. Joining at 1x and fixed 2x xBRZ do not need a scale decision.
struct SpriteLayout {
    void (*prepare)(const Frame&, std::span<const std::uint8_t>,
                    std::span<const std::uint32_t, 1024>, const SpriteCallbacks&) = nullptr;
    unsigned (*scale)(SpriteFilter, unsigned viewport_width, unsigned render_width,
                      unsigned guest_width) noexcept = nullptr;

    constexpr bool valid() const noexcept { return prepare && scale; }
};

// Opt-in assembler for 16x16 Palette4 tiles, 2x native magnification and
// whole-tile or half-tile overlaps. Ports with other layouts supply their own.
extern const SpriteLayout kPalette4SpriteLayout;

inline void prepare_sprite_tiles(const Frame& frame, std::span<const std::uint8_t> vram,
                                 std::span<const std::uint32_t, 1024> palette,
                                 const SpriteCallbacks& callbacks) {
    if (frame.sprite_layout && frame.sprite_layout->valid())
        frame.sprite_layout->prepare(frame, vram, palette, callbacks);
}

}  // namespace dream::render
