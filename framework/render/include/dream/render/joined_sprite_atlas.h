#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

#include "dream/render/display_list.h"
#include "dream/render/sprite_filter.h"

namespace dream::render {

// Assembled RGBA canvases for backends without compute. Original linear join
// binds each tagged quad onto its reconstructed image so bilinear sampling can
// cross the internal seams.
class JoinedSpriteAtlas {
public:
    static constexpr std::uint32_t kSamplerTsp = 1u << 13;  // Bilinear, non-tiled (clamped).
    struct Image {
        unsigned width = 0, height = 0;
        std::vector<std::uint32_t> pixels;
    };
    struct Binding {
        std::size_t image = 0;
        SpriteRegion region{};
    };

    void prepare(const Frame& frame, std::span<const std::uint8_t> vram,
                 std::span<const std::uint32_t, 1024> palette, bool enable);

    // Call before the normal texture pass to retain the guest textures and UVs
    // of any canvas the backend could not upload.
    void drop_image(std::size_t index);

    std::size_t size() const noexcept { return bindings_.size(); }
    std::size_t image_count() const noexcept { return images_.size(); }
    const Image& image(std::size_t index) const { return images_[index]; }
    const Binding* find(std::uint32_t first) const {
        const auto it = bindings_.find(first);
        return it == bindings_.end() ? nullptr : &it->second;
    }
    std::span<const Vertex> vertices(const Frame& frame);

private:
    std::unordered_map<std::uint64_t, std::size_t> keys_;
    std::unordered_map<std::uint32_t, Binding> bindings_;
    std::vector<Image> images_;
    std::vector<Vertex> vertices_;
};

}  // namespace dream::render
