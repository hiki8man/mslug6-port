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
    using TextureTransform =
        std::function<void(const TextureInfo&, std::uint64_t, std::span<std::uint32_t>)>;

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
                       std::uint32_t height, bool crop_448p);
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
        bool dirty = true;
    };
    struct Binding {
        ID3D11ShaderResourceView* view = nullptr;
        ID3D11SamplerState* sampler = nullptr;
        std::uint64_t hash = 0;
    };

    bool create_shaders();
    bool create_states();
    bool update_vertices(std::span<const Vertex> vertices);
    void prepare_textures(const Frame& frame);
    Binding texture(std::uint32_t tcw, std::uint32_t tsp, bool tiled);
    ID3D11SamplerState* sampler(std::uint32_t tsp, bool tiled);
    ID3D11BlendState* blend_state(unsigned src, unsigned dst);
    bool read_texture(ID3D11Texture2D* texture, std::vector<std::uint32_t>& pixels);
    bool check(HRESULT result, const char* operation);

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGISwapChain1> swapchain_;
    ComPtr<ID3D11Texture2D> back_buffer_;
    ComPtr<ID3D11RenderTargetView> back_rtv_;
    ComPtr<ID3D11Texture2D> read_buffer_;
    ComPtr<ID3D11VertexShader> geometry_vs_, present_vs_;
    ComPtr<ID3D11PixelShader> geometry_ps_, present_ps_;
    ComPtr<ID3D11InputLayout> input_layout_;
    ComPtr<ID3D11Buffer> vertices_, frame_constants_, draw_constants_;
    std::array<ComPtr<ID3D11DepthStencilState>, 16> depth_states_;
    std::array<ComPtr<ID3D11RasterizerState>, 4> raster_states_;
    std::array<ComPtr<ID3D11BlendState>, 64> blend_states_;
    std::unordered_map<unsigned, ComPtr<ID3D11SamplerState>> samplers_;

    std::span<const std::uint8_t> vram_;
    TextureTransform transform_;
    std::array<std::uint32_t, 1024> palette_{};
    std::unordered_map<std::uint64_t, Texture> textures_;
    std::unordered_map<std::uint64_t, Binding> bindings_;
    std::vector<std::uint32_t> decoded_pixels_, presented_pixels_;
    Target uploaded_;
    std::size_t vertex_capacity_ = 0;
    std::uint32_t width_ = 0, height_ = 0, presented_width_ = 0, presented_height_ = 0;
    bool vsync_ = true, allow_tearing_ = false;
    std::string error_;
};

}  // namespace dream::render::dx11
