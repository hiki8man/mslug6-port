#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "dream/render/display_list.h"
#include "dream/render/fog.h"
#include "dream/render/joined_sprite_atlas.h"
#include "dream/render/linear_sprite_atlas.h"
#include "dream/render/presentation.h"
#include "dream/render/sprite_atlas.h"
#include "dream/render/texture.h"

struct SDL_Window;
struct SDL_GLContextState;

namespace dream::render::gl {

struct Target {
    std::uint32_t width = 0, height = 0;
    unsigned framebuffer = 0, colour = 0, depth = 0;
};

class Renderer {
public:
    using TextureTransform = ::dream::render::TextureTransform;

    Renderer() = default;
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    bool create(SDL_Window* window, bool vsync, bool validation);
    bool resize_target(Target& target, std::uint32_t width, std::uint32_t height);
    void set_memory(std::span<const std::uint8_t> vram, TextureTransform transform);
    bool set_palette(const std::uint32_t* words, PaletteFormat format);
    void invalidate_range(std::uint32_t begin, std::uint32_t end);
    std::uint64_t texture_hash(const Polygon& polygon) const;
    bool render(Target& target, Frame& frame, float alpha_ref, const FogSettings& fog,
                const std::function<void()>& textures_ready);
    bool begin_present(std::uint32_t width, std::uint32_t height);
    void present_image(const Target* target, const std::uint32_t* pixels, std::uint32_t width,
                       std::uint32_t height, PresentationOptions presentation);
    bool end_present(bool capture);
    bool readback(const Target& target, std::vector<std::uint32_t>& pixels);
    bool read_presented(std::vector<std::uint8_t>& rgb, std::uint32_t& width,
                        std::uint32_t& height) const;

    const std::string& error() const noexcept { return error_; }
    unsigned linear_level = 0;
    std::size_t filtered_sprite_quads() const noexcept {
        return joined_atlas_.size() + linear_atlas_.size();
    }
    std::uint32_t decoded = 0, failed = 0, overwritten = 0;

private:
    struct Texture {
        TextureInfo info;
        unsigned image = 0;
        std::uint64_t hash = 0;
        std::uint64_t last_used_frame = 0;
        bool dirty = true;
        bool gpu_palette = false;
    };
    struct Binding {
        unsigned image = 0;
        bool tiled = false;
        bool gpu_palette = false;
        std::uint64_t hash = 0;
        std::uint64_t cache_key = 0;
        std::array<float, 4> tile{};
    };

    bool create_shaders();
    void prepare_textures(const Frame& frame);
    void evict_textures(std::size_t target, bool force);
    Binding texture(const SpriteAtlas::Entry& source);
    unsigned sampler(std::uint32_t tsp, bool tiled);
    void read_pixels(std::uint32_t width, std::uint32_t height, std::vector<std::uint32_t>& pixels);

    SDL_Window* window_ = nullptr;
    SDL_GLContextState* context_ = nullptr;
    unsigned geometry_program_ = 0, present_program_ = 0;
    unsigned vao_ = 0, vertices_ = 0, fog_buffer_ = 0;
    int geometry_clip_ = -1, geometry_flags_ = -1, geometry_alpha_ = -1, geometry_tile_ = -1;
    int present_vertical_ = -1, present_texel_ = -1, present_taps_ = -1;

    std::span<const std::uint8_t> vram_;
    TextureTransform transform_;
    std::array<std::uint32_t, 1024> palette_{};
    std::unordered_map<std::uint64_t, Texture> textures_;
    std::uint64_t frame_index_ = 0;
    std::unordered_map<std::uint64_t, Binding> bindings_;
    std::unordered_map<unsigned, unsigned> samplers_;
    SpriteAtlas atlas_;
    LinearSpriteAtlas linear_atlas_;
    JoinedSpriteAtlas joined_atlas_;
    std::vector<unsigned> atlas_images_;
    struct JoinedTexture {
        unsigned image = 0;
        std::uint32_t width = 0, height = 0;
    };
    std::vector<JoinedTexture> joined_images_;
    std::vector<std::uint32_t> decoded_pixels_, presented_pixels_;
    std::vector<std::uint8_t> decoded_indices_;
    unsigned palette_texture_ = 0;
    bool palette_dirty_ = true;
    unsigned uploaded_ = 0;
    std::uint32_t uploaded_width_ = 0, uploaded_height_ = 0;
    std::uint32_t width_ = 0, height_ = 0, presented_width_ = 0, presented_height_ = 0;
    std::string error_;
};

}  // namespace dream::render::gl
