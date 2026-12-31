#include "dream/render/joined_sprite_atlas.h"

namespace dream::render {

void JoinedSpriteAtlas::prepare(const Frame& frame, std::span<const std::uint8_t> vram,
                                std::span<const std::uint32_t, 1024> palette, bool enable) {
    keys_.clear();
    bindings_.clear();
    images_.clear();
    if (!enable)
        return;

    const auto scale = [&](std::uint64_t key, unsigned width, unsigned height,
                           std::span<const std::uint32_t> pixels) {
        if (!width || !height || width > pixels.size() / height)
            return SpriteScaleResult{false, SpriteFallback::ImageTooLarge, pixels.size_bytes()};
        pixels = pixels.first(static_cast<std::size_t>(width) * height);
        if (!keys_.contains(key)) {
            keys_.emplace(key, images_.size());
            images_.push_back({width, height, {pixels.begin(), pixels.end()}});
        }
        return SpriteScaleResult{true};
    };
    const auto bind = [&](std::uint32_t first, std::uint64_t key, const SpriteRegion& region) {
        const auto it = keys_.find(key);
        if (it == keys_.end() || first > frame.vertices.size() || frame.vertices.size() - first < 4)
            return;
        bindings_.emplace(first, Binding{it->second, region});
    };
    prepare_sprite_tiles(frame, vram, palette, {scale, bind, [](const SpriteFallbackDraw&) {}});
}

void JoinedSpriteAtlas::drop_image(std::size_t index) {
    std::erase_if(bindings_, [index](const auto& entry) { return entry.second.image == index; });
}

std::span<const Vertex> JoinedSpriteAtlas::vertices(const Frame& frame) {
    if (bindings_.empty())
        return frame.vertices;
    vertices_ = frame.vertices;
    for (const auto& [first, binding] : bindings_) {
        const auto& region = binding.region;
        for (unsigned corner = 0; corner < 4; ++corner) {
            auto& vertex = vertices_[first + corner];
            vertex.u = (corner & 2u) ? region.u1 : region.u0;
            vertex.v = (corner & 1u) ? region.v1 : region.v0;
        }
    }
    return vertices_;
}

}  // namespace dream::render
