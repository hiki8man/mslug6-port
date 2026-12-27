#include "dream/render/vk/renderer.h"

namespace dream::render::vk {

void Renderer::prepare_sprites(VkCommandBuffer upload, const Frame& frame) {
    prepare_sprite_tiles(
        frame, textures_.sprite_vram(), textures_.sprite_palette(),
        {
            [&](std::uint64_t key, unsigned width, unsigned height,
                std::span<const std::uint32_t> pixels) -> render::SpriteScaleResult {
                if (textures_.find_scaled_sprite(key))
                    return {true};
                const auto result = textures_.scale_sprite(upload, key, width, height, pixels);
                return {result.set != VK_NULL_HANDLE, result.fallback, result.requested_bytes};
            },
            [&](std::uint32_t vertex, std::uint64_t key, const SpriteRegion& region) {
                frame_sprites_.emplace(vertex,
                                       SpriteBinding{textures_.find_scaled_sprite(key), region});
            },
            [&](const SpriteFallbackDraw& draw) { sprite_fallbacks_.push_back(draw); },
        });
    textures_.flush_sprite_dispatches(upload);
}

}  // namespace dream::render::vk
