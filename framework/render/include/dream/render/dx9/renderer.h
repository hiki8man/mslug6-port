#pragma once

#include <array>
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

#include <d3d9.h>
#include <wrl/client.h>

struct SDL_Window;

namespace dream::render::dx9 {

using Microsoft::WRL::ComPtr;

struct Target {
    std::uint32_t width = 0, height = 0;
    ComPtr<IDirect3DTexture9> colour;
    ComPtr<IDirect3DSurface9> surface, depth;
};

class Renderer {
public:
    using TextureTransform = ::dream::render::TextureTransform;

    bool create(SDL_Window* window, bool vsync, bool validation, bool classic = false);
#ifdef DREAM_WITH_DX9_CLASSIC
    // Run on the device's creating thread, outside any render/ImGui scene.
    bool prepare_frame(std::uint32_t width, std::uint32_t height,
                       const std::function<void()>& before_reset,
                       const std::function<bool()>& after_reset);
    bool device_lost() const noexcept { return device_lost_; }
#endif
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

    IDirect3DDevice9* device() const noexcept { return device_.Get(); }
    const std::string& error() const noexcept { return error_; }
    std::size_t filtered_sprite_quads() const noexcept {
        return joined_atlas_.size() + linear_atlas_.size();
    }
    unsigned linear_level = 0;
    std::uint32_t decoded = 0, failed = 0, overwritten = 0;

private:
    struct Texture {
        TextureInfo info;
        ComPtr<IDirect3DTexture9> image;
        std::uint64_t hash = 0;
        std::uint64_t last_used_frame = 0;
        bool dirty = true;
        bool gpu_palette = false;
    };
    struct Binding {
        IDirect3DTexture9* image = nullptr;
        bool tiled = false;
        bool gpu_palette = false;
        std::uint64_t hash = 0;
        std::uint64_t cache_key = 0;
        float inv_width = 0.0f, inv_height = 0.0f;
        // Positive w selects an ordinary tile, negative w a softened one.
        std::array<float, 4> tile{};
    };

    bool create_shaders();
    bool update_vertices(std::span<const Vertex> vertices);
    bool upload_texture(IDirect3DTexture9* texture, std::uint32_t width, std::uint32_t height,
                        const std::uint32_t* pixels);
    bool upload_indices(IDirect3DTexture9* texture, std::uint32_t width, std::uint32_t height,
                        const std::uint8_t* indices);
    bool update_fog_table(const FogSettings& fog);
    bool update_palette_texture();
    bool prepare_textures(const Frame& frame);
    void evict_textures(std::size_t target, bool force);
    Binding texture(const SpriteAtlas::Entry& source);
    void set_sampler(DWORD slot, std::uint32_t tsp, bool tiled);
    bool read_surface(IDirect3DSurface9* surface, std::vector<std::uint32_t>& pixels);
    bool check(HRESULT result, const char* operation);

    HRESULT get_back_buffer(IDirect3DSurface9** surface) const;
    ComPtr<IDirect3DDevice9> device_;
    ComPtr<IDirect3DDevice9Ex> device_ex_;
#ifdef DREAM_WITH_DX9_CLASSIC
    ComPtr<IDirect3DSwapChain9> resized_chain_;
    bool device_lost_ = false, reset_pending_ = false;
#endif
    ComPtr<IDirect3DVertexShader9> geometry_vs_, present_vs_;
    ComPtr<IDirect3DPixelShader9> geometry_ps_, present_ps_;
    ComPtr<IDirect3DVertexDeclaration9> geometry_layout_, present_layout_;
    ComPtr<IDirect3DVertexBuffer9> vertices_;
    ComPtr<IDirect3DTexture9> fog_texture_, palette_texture_, uploaded_;
    ComPtr<IDirect3DSurface9> read_buffer_;
    D3DPRESENT_PARAMETERS presentation_{};
    D3DFORMAT depth_format_ = D3DFMT_D24S8;
    D3DFORMAT texture_format_ = D3DFMT_A8R8G8B8;
    bool supports_l8_ = false;
    bool palette_dirty_ = true;

    std::span<const std::uint8_t> vram_;
    TextureTransform transform_;
    std::array<std::uint32_t, 1024> palette_{};
    std::array<std::uint32_t, 128> fog_texels_{};
    std::unordered_map<std::uint64_t, Texture> textures_;
    std::uint64_t frame_index_ = 0;
    std::unordered_map<std::uint64_t, Binding> bindings_;
    std::vector<ComPtr<IDirect3DTexture9>> sprite_atlases_;
    struct JoinedTexture {
        ComPtr<IDirect3DTexture9> image;
        std::uint32_t width = 0, height = 0;
    };
    std::vector<JoinedTexture> joined_images_;
    SpriteAtlas atlas_;
    LinearSpriteAtlas linear_atlas_;
    JoinedSpriteAtlas joined_atlas_;
    std::vector<std::uint32_t> decoded_pixels_, presented_pixels_;
    std::vector<std::uint8_t> decoded_indices_;
    std::size_t vertex_capacity_ = 0;
    std::uint32_t uploaded_width_ = 0, uploaded_height_ = 0;
    std::uint32_t width_ = 0, height_ = 0, presented_width_ = 0, presented_height_ = 0;
    std::string error_;
};

}  // namespace dream::render::dx9
