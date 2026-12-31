#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

#include "dream/render/display_list.h"
#include "dream/render/texture.h"

namespace dream::render {

// Per-frame packing for small PVR textures. GPU pages belong to each backend.
class SpriteAtlas {
public:
    using TextureTransform = ::dream::render::TextureTransform;
    static constexpr unsigned kSide = 256;
    static constexpr unsigned kTile = 16;

    struct Entry {
        std::uint32_t tcw = 0, tsp = 0;
        TextureInfo info;
        bool valid = false;
        bool tiled = false;
        bool filtered = false;
        bool needs_transform = false;
        std::size_t page = 0;
        std::uint64_t hash = 0;
        // Pixel origin, inverse page side, tile side. Zero for standalone textures.
        std::array<float, 4> tile{};
        bool packed() const noexcept { return tile[3] != 0; }
        // Shader palette interpolation can round differently from hardware
        // filtering of decoded RGBA. A frame binding is shared by all samplers.
        bool use_gpu_palette() const noexcept {
            return valid && !filtered && is_gpu_palette_eligible(info, needs_transform);
        }
        // TEXT_CONTROL is constant within a frame, but a persistent texture
        // can be reused with a different pitch next frame. Vulkan uses bit 6
        // for its sampler's tiling mode.
        std::uint64_t cache_key() const noexcept {
            return SpriteAtlas::key(tcw, tsp) | (static_cast<std::uint64_t>(info.stride) << 7);
        }
    };

    // Texture size lives in TSP. Filtering and blending are per-draw state.
    static constexpr std::uint64_t key(std::uint32_t tcw, std::uint32_t tsp) {
        return (static_cast<std::uint64_t>(tcw) << 32) | (tsp & 63u);
    }
    static constexpr std::uint64_t key(const Polygon& p) { return key(p.tcw, p.tsp); }

    SpriteAtlas();
    ~SpriteAtlas();
    SpriteAtlas(SpriteAtlas&&) noexcept;
    SpriteAtlas& operator=(SpriteAtlas&&) noexcept;
    SpriteAtlas(const SpriteAtlas&) = delete;
    SpriteAtlas& operator=(const SpriteAtlas&) = delete;

    // Skip draws already covered by a filtered sprite, never an entire texture key.
    void prepare(const Frame& frame, std::span<const std::uint8_t> vram,
                 std::span<const std::uint32_t, 1024> palette, const TextureTransform& transform,
                 const std::function<bool(const Polygon&)>& skip = {});

    const auto& entries() const noexcept { return entries_; }
    std::size_t page_count() const noexcept { return page_count_; }
    std::span<const std::uint32_t> page(std::size_t index) const { return pages_[index]; }
    bool page_dirty(std::size_t index) const noexcept {
        return index < page_dirty_.size() && page_dirty_[index] != 0;
    }

private:
    struct SlotState {
        std::uint64_t key = 0;
        std::uint64_t hash = 0;
        bool transformed = false;
        bool occupied = false;
        bool used_this_frame = false;
    };
    struct WorkerPool;
    std::unordered_map<std::uint64_t, Entry> entries_;
    std::vector<std::vector<std::uint32_t>> pages_;
    std::vector<std::uint8_t> page_dirty_;
    std::vector<SlotState> slots_;
    std::unordered_map<std::uint64_t, std::size_t> key_to_slot_;
    std::vector<std::size_t> free_slots_;  // min-heap (std::greater<>)
    std::unique_ptr<WorkerPool> workers_;
    std::array<std::uint32_t, 1024> last_palette_{};
    PaletteHashes palette_hashes_{};
    bool have_palette_ = false;
    std::size_t page_count_ = 0;
};

}  // namespace dream::render
