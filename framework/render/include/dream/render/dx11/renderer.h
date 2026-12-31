#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "dream/render/display_list.h"
#include "dream/render/dx11/strip_batch.h"
#include "dream/render/fog.h"
#include "dream/render/linear_sprite_atlas.h"
#include "dream/render/presentation.h"
#include "dream/render/sprite_atlas.h"
#include "dream/render/sprite_filter.h"
#include "dream/render/texture.h"

#include <d3d11.h>
#include <dxgi1_5.h>
#include <wrl/client.h>

struct SDL_Window;

namespace dream::render::dx11 {

using Microsoft::WRL::ComPtr;

struct Target {
    std::uint32_t width = 0, height = 0;
    ComPtr<ID3D11Texture2D> colour;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> view;
    ComPtr<ID3D11DepthStencilView> depth;
};

class Renderer {
public:
    using TextureTransform = ::dream::render::TextureTransform;

    ~Renderer();
    void set_batch_mode(BatchMode mode) noexcept { batch_mode_ = mode; }
    bool create(SDL_Window* window, bool vsync, bool validation);
    bool resize_target(Target& target, std::uint32_t width, std::uint32_t height);
    void set_memory(std::span<const std::uint8_t> vram, TextureTransform transform);
    bool set_palette(const std::uint32_t* words, PaletteFormat format);
    void invalidate_range(std::uint32_t begin, std::uint32_t end);
    std::uint64_t texture_hash(const Polygon& polygon) const;
    void set_sprite_filter(SpriteFilter filter, unsigned scale);
    bool render(Target& target, Frame& frame, float alpha_ref, const FogSettings& fog,
                float integer_texture_step, const std::function<void()>& textures_ready);
    std::size_t filtered_sprite_quads() const noexcept {
        return frame_sprites_.size() + linear_atlas_.size();
    }
    std::span<const SpriteFallbackDraw> sprite_fallbacks() const noexcept {
        return sprite_fallbacks_;
    }
    const SpriteCacheStats& sprite_cache_stats() const noexcept { return sprite_cache_; }

    bool begin_present(std::uint32_t width, std::uint32_t height);
    void present_image(const Target* target, const std::uint32_t* pixels, std::uint32_t width,
                       std::uint32_t height, PresentationOptions presentation, bool smooth);
    bool end_present(bool capture);
    bool readback(const Target& target, std::vector<std::uint32_t>& pixels);
    bool read_presented(std::vector<std::uint8_t>& rgb, std::uint32_t& width,
                        std::uint32_t& height) const;

    ID3D11Device* device() const noexcept { return device_.Get(); }
    ID3D11DeviceContext* context() const noexcept { return context_.Get(); }
    const std::string& error() const noexcept { return error_; }
    std::uint32_t decoded = 0, failed = 0, overwritten = 0;

private:
    struct Texture {
        TextureInfo info;
        ComPtr<ID3D11Texture2D> image;
        ComPtr<ID3D11ShaderResourceView> view;
        std::uint64_t hash = 0;
        std::uint64_t last_used_frame = 0;
        bool dirty = true;
        bool gpu_palette = false;
        bool native16 = false;
    };
    struct Binding {
        ID3D11ShaderResourceView* view = nullptr;
        bool tiled = false;
        bool gpu_palette = false;
        std::uint64_t hash = 0;
        std::uint64_t cache_key = 0;
        std::array<float, 4> tile{};
    };
    struct AtlasPage {
        ComPtr<ID3D11Texture2D> image;
        ComPtr<ID3D11ShaderResourceView> view;
    };

    struct SpriteBinding {
        ID3D11ShaderResourceView* view;
        SpriteRegion region;
    };
    struct StreamBuffer {
        ComPtr<ID3D11Buffer> buffer;
        std::size_t capacity = 0;
    };

    bool create_shaders();
    bool create_atlas_shaders();
    void prepare_batches(std::size_t vertex_count, float integer_texture_step, bool split_layers);
    void bind_geometry(Target& target);
    bool draw_items(std::span<const Vertex> vertices, float alpha_ref, float integer_texture_step,
                    ID3D11SamplerState* sprite_sampler, bool premultiplied, std::size_t begin,
                    std::size_t end);
    enum class CompositePass { Background, Depth, Overlay };
    bool composite(Target& target, CompositePass pass);
    bool render_hires(Target& target, std::span<const Vertex> vertices, float alpha_ref,
                      float integer_texture_step, ID3D11SamplerState* sprite_sampler,
                      bool premultiplied);
    bool ensure_sprite_pipeline(SpriteFilter filter);
    bool probe_sprite_compute();
    bool prepare_filtered_sprites(const Frame& frame);
    SpriteScaleResult scale_sprite(std::uint64_t key, unsigned width, unsigned height,
                                   std::span<const std::uint32_t> pixels);
    bool create_states();
    bool update_constants(ID3D11Buffer* buffer, const void* data, std::size_t bytes);
    bool map_stream(StreamBuffer& stream, UINT bind, std::size_t bytes,
                    D3D11_MAPPED_SUBRESOURCE& mapped);
    bool upload(StreamBuffer& stream, UINT bind, std::span<const std::byte> data);
    bool prepare_textures(const Frame& frame);
    void evict_textures(std::size_t target, bool force);
    Binding texture(const SpriteAtlas::Entry& source);
    ID3D11SamplerState* sampler(std::uint32_t tsp, bool tiled);
    ID3D11BlendState* blend_state(unsigned src, unsigned dst);
    bool read_texture(ID3D11Texture2D* texture, std::vector<std::uint32_t>& pixels);
    bool check(HRESULT result, const char* operation);

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGISwapChain> swapchain_;
    ComPtr<ID3D11Texture2D> back_buffer_;
    ComPtr<ID3D11RenderTargetView> back_rtv_;
    ComPtr<ID3D11Texture2D> read_buffer_;
    ComPtr<ID3D11VertexShader> geometry_vs_, present_vs_;
    ComPtr<ID3D11PixelShader> geometry_ps_, present_ps_;
    ComPtr<ID3D11InputLayout> input_layout_;
    ComPtr<ID3D11VertexShader> atlas_vs_;
    ComPtr<ID3D11PixelShader> atlas_ps_;
    ComPtr<ID3D11InputLayout> atlas_layout_;
    ComPtr<ID3D11VertexShader> composite_vs_;
    ComPtr<ID3D11PixelShader> restore_ps_, copy_depth_ps_;
    ComPtr<ID3D11ComputeShader> linear_shader_, xbrz_shader_;
    ComPtr<ID3D11Buffer> sprite_constants_;
    ComPtr<ID3D11Texture2D> sprite_source_;
    ComPtr<ID3D11ShaderResourceView> sprite_source_view_;
    ComPtr<ID3D11Buffer> frame_constants_, draw_constants_;
    StreamBuffer vertices_, indices_, origins_;
    std::array<ComPtr<ID3D11DepthStencilState>, 16> depth_states_;
    std::array<ComPtr<ID3D11RasterizerState>, 4> raster_states_;
    std::array<ComPtr<ID3D11BlendState>, 64> blend_states_;
    std::unordered_map<unsigned, ComPtr<ID3D11SamplerState>> samplers_;

    std::span<const std::uint8_t> vram_;
    TextureTransform transform_;
    std::array<std::uint32_t, 1024> palette_{};
    std::unordered_map<std::uint64_t, Texture> textures_;
    std::uint64_t frame_index_ = 0;
    std::unordered_map<std::uint64_t, Binding> bindings_;
    SpriteAtlas atlas_;
    LinearSpriteAtlas linear_atlas_;
    std::vector<AtlasPage> atlas_pages_, linear_pages_;
    std::vector<std::uint32_t> decoded_pixels_, presented_pixels_;
    std::vector<std::uint16_t> decoded_16bit_;
    std::vector<std::uint8_t> decoded_indices_;
    std::array<DXGI_FORMAT, 3> native16_formats_{};
    ComPtr<ID3D11Texture2D> palette_texture_;
    ComPtr<ID3D11ShaderResourceView> palette_view_;
    bool palette_dirty_ = true;
    std::unordered_map<std::uint64_t, ComPtr<ID3D11ShaderResourceView>> scaled_sprites_;
    std::unordered_map<std::uint32_t, SpriteBinding> frame_sprites_;
    std::vector<SpriteFallbackDraw> sprite_fallbacks_;
    std::vector<DrawItem> items_;
    StripBatch batch_;
    BatchMode batch_mode_ = BatchMode::Off;
    bool batch_stats_ = false;
    std::uint64_t frames_ = 0, strips_ = 0, draws_ = 0, atlas_runs_ = 0;
    struct {
        unsigned long long direct = 0, vertices = 0, fallback = 0;
        bool timings = false;
        unsigned long long frames = 0, texture_ns = 0, upload_ns = 0, setup_ns = 0;
        unsigned long long sort_ns = 0, batch_ns = 0, submit_ns = 0;
    } native_;
    std::vector<Vertex> filtered_vertices_;
    SpriteFilter sprite_filter_ = SpriteFilter::None;
    SpriteCacheStats sprite_cache_;
    unsigned sprite_scale_ = 0;
    std::uint32_t sprite_source_width_ = 0, sprite_source_height_ = 0;
    bool sprite_cache_full_ = false;
    bool sprite_cs_bound_ = false;
    bool sprite_source_dirty_ = false;
    bool sprite_compute_probed_ = false;
    bool sprite_compute_available_ = true;
    Target uploaded_, base_layer_;
    ComPtr<ID3D11ShaderResourceView> base_depth_;
    AtlasPage before_layer_;
    std::uint32_t width_ = 0, height_ = 0, presented_width_ = 0, presented_height_ = 0;
    bool vsync_ = true, allow_tearing_ = false;
    std::string error_;
};

}  // namespace dream::render::dx11
