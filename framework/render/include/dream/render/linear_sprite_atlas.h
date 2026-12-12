#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "dream/render/sprite_atlas.h"

namespace dream::render {

// Source tiles for the GL 3.3 and D3D9 pixel shaders. Each tile has a one-texel
// border from the reconstructed sprite so a bilinear tap can cross an internal seam.
class LinearSpriteAtlas {
public:
    static constexpr unsigned kSide = SpriteAtlas::kSide;
    static constexpr unsigned level_for_width(unsigned width) { return width >= 2 * 640 ? 4u : 2u; }

    struct Binding {
        std::size_t page;
        // Source origin, linear offset of the optional ownership mask (0 = none),
        // negative expansion level to distinguish this path from ordinary atlas tiles.
        std::array<float, 4> tile;
    };

    void prepare(const Frame& frame, std::span<const std::uint8_t> vram,
                 std::span<const std::uint32_t, 1024> palette, unsigned level);

    std::size_t size() const noexcept { return bindings_.size(); }
    std::size_t page_count() const noexcept { return page_count_; }
    std::span<const std::uint32_t> page(std::size_t index) const { return pages_[index]; }
    const Binding* find(std::uint32_t first) const {
        const auto it = bindings_.find(first);
        return it == bindings_.end() ? nullptr : &it->second;
    }
    std::span<const Vertex> vertices(const Frame& frame);

private:
    std::unordered_map<std::uint32_t, Binding> bindings_;
    std::vector<Vertex> vertices_;
    std::vector<std::vector<std::uint32_t>> pages_;
    std::size_t page_count_ = 0;
};

}  // namespace dream::render
