#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

#include "dream/render/display_list.h"

namespace dream::render {

enum class SpriteFilter { ScaleNxPlus, Xbrz, LinearSoftening };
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

// The game tags eligible draws before dispatch. Every filter uses the same set.
void prepare_sprite_tiles(const Frame& frame, std::span<const std::uint8_t> vram,
                          std::span<const std::uint32_t, 1024> palette,
                          const SpriteCallbacks& callbacks);

}  // namespace dream::render
