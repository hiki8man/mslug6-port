#include "dream/render/dx11/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <utility>

#include "dream/render/presentation.h"
#include "dream/render/tsp.h"

#include "../d3d_runtime.h"
#include "dx11_geometry_pixel.h"
#include "dx11_geometry_vertex.h"
#include "dx11_present_pixel.h"
#include "dx11_present_vertex.h"
#include "dx11_sprite_linear_softening.h"
#include "dx11_sprite_scale_nx_plus.h"
#include "dx11_sprite_xbrz.h"
#include <SDL3/SDL.h>

namespace dream::render::dx11 {
namespace {

constexpr float kBlack[] = {0, 0, 0, 1};
constexpr DXGI_FORMAT kColourFormat = DXGI_FORMAT_R8G8B8A8_UNORM;

struct FrameConstants {
    float scale[2], offset[2];
    float table_colour[4], vertex_colour[4], clamp_min[4], clamp_max[4], fog_params[4];
    float table[64][4];
};

struct DrawConstants {
    float clip[4];
    std::uint32_t mode, clip_mode;
    float alpha_ref, texture_step;
    float texture_uv_bounds[4];
    SpriteMask sprite_skip;
    std::array<float, 4> sprite_tile;
};

struct DrawItem {
    const Polygon* polygon;
    float depth;
    bool translucent, punch_through;
};

D3D11_TEXTURE2D_DESC texture_desc(std::uint32_t width, std::uint32_t height) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.ArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Format = kColourFormat;
    return desc;
}

void unpack_rgba(std::uint32_t rgba, float* out) {
    for (unsigned i = 0; i < 4; ++i) out[i] = static_cast<float>((rgba >> (i * 8)) & 255u) / 255.0f;
}

D3D11_TEXTURE_ADDRESS_MODE address_mode(bool clamp, bool flip, bool tiled) {
    return clamp || !tiled ? D3D11_TEXTURE_ADDRESS_CLAMP
                           : (flip ? D3D11_TEXTURE_ADDRESS_MIRROR : D3D11_TEXTURE_ADDRESS_WRAP);
}

}  // namespace

bool Renderer::check(HRESULT result, const char* operation) {
    if (SUCCEEDED(result))
        return true;
    char code[16]{};
    std::snprintf(code, sizeof code, "0x%08lx", static_cast<unsigned long>(result));
    error_ = std::string(operation) + " failed (" + code + ')';
    return false;
}

bool Renderer::create(SDL_Window* window, bool vsync, bool validation) {
    static const D3dRuntime runtime(L"d3d11.dll");
    const auto create_device = runtime.find<decltype(&D3D11CreateDevice)>("D3D11CreateDevice");
    if (!create_device) {
        error_ = "Direct3D 11 runtime unavailable";
        return false;
    }
    vsync_ = vsync;
    const auto hwnd = static_cast<HWND>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (!hwnd) {
        error_ = "SDL window has no Win32 handle";
        return false;
    }
    constexpr D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    if (!check(create_device(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                             validation ? D3D11_CREATE_DEVICE_DEBUG : 0u, &level, 1,
                             D3D11_SDK_VERSION, &device_, nullptr, &context_),
               "D3D11CreateDevice"))
        return false;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory> factory;
    if (!check(device_.As(&dxgi), "DXGI device") ||
        !check(dxgi->GetAdapter(&adapter), "DXGI adapter") ||
        !check(adapter->GetParent(IID_PPV_ARGS(&factory)), "DXGI factory"))
        return false;
    DXGI_ADAPTER_DESC adapter_info{};
    if (SUCCEEDED(adapter->GetDesc(&adapter_info)))
        std::printf("window: Direct3D 11 on %ls\n", adapter_info.Description);
    // Some older DXGI runtimes expose IDXGIFactory2 but reject flip-discard.
    // Fall back on either failure without relying on the reported OS version.
    ComPtr<IDXGIFactory2> factory2;
    ComPtr<IDXGISwapChain1> flip;
    HRESULT flip_result = factory.As(&factory2);
    allow_tearing_ = false;
    if (SUCCEEDED(flip_result)) {
        BOOL tearing = FALSE;
        ComPtr<IDXGIFactory5> factory5;
        if (!vsync_ && SUCCEEDED(factory.As(&factory5)) &&
            SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing,
                                                    sizeof tearing)))
            allow_tearing_ = tearing != FALSE;
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Format = kColourFormat;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.Flags = allow_tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;
        flip_result =
            factory2->CreateSwapChainForHwnd(device_.Get(), hwnd, &desc, nullptr, nullptr, &flip);
    }
    if (SUCCEEDED(flip_result)) {
        swapchain_ = std::move(flip);
    } else {
        allow_tearing_ = false;
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferDesc.Format = kColourFormat;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 1;
        desc.OutputWindow = hwnd;
        desc.Windowed = TRUE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        if (!check(factory->CreateSwapChain(device_.Get(), &desc, &swapchain_), "CreateSwapChain"))
            return false;
        std::printf("window: Direct3D 11 legacy discard (flip-discard failed: 0x%08lx)\n",
                    static_cast<unsigned long>(flip_result));
    }
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    return create_shaders() && create_states();
}

bool Renderer::create_shaders() {
    if (!check(device_->CreateVertexShader(dx11_geometry_vertex, sizeof dx11_geometry_vertex,
                                           nullptr, &geometry_vs_),
               "geometry vertex shader") ||
        !check(device_->CreatePixelShader(dx11_geometry_pixel, sizeof dx11_geometry_pixel, nullptr,
                                          &geometry_ps_),
               "geometry pixel shader") ||
        !check(device_->CreateVertexShader(dx11_present_vertex, sizeof dx11_present_vertex, nullptr,
                                           &present_vs_),
               "present vertex shader") ||
        !check(device_->CreatePixelShader(dx11_present_pixel, sizeof dx11_present_pixel, nullptr,
                                          &present_ps_),
               "present pixel shader"))
        return false;
    constexpr D3D11_INPUT_ELEMENT_DESC layout[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, x),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, u),
         D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, kColourFormat, 0, offsetof(Vertex, base), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 1, kColourFormat, 0, offsetof(Vertex, offset), D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (!check(device_->CreateInputLayout(layout, ARRAYSIZE(layout), dx11_geometry_vertex,
                                          sizeof dx11_geometry_vertex, &input_layout_),
               "geometry input layout"))
        return false;
    D3D11_BUFFER_DESC desc{};
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    desc.ByteWidth = sizeof(FrameConstants);
    if (!check(device_->CreateBuffer(&desc, nullptr, &frame_constants_), "frame constants"))
        return false;
    desc.ByteWidth = sizeof(DrawConstants);
    if (!check(device_->CreateBuffer(&desc, nullptr, &draw_constants_), "draw constants"))
        return false;

    const auto create_filter = [&](SpriteFilter filter, const void* bytecode, std::size_t size) {
        return check(device_->CreateComputeShader(bytecode, size, nullptr,
                                                  &sprite_shaders_[static_cast<unsigned>(filter)]),
                     "sprite compute shader");
    };
    desc.ByteWidth = 16;
    return create_filter(SpriteFilter::LinearSoftening, dx11_sprite_linear_softening,
                         sizeof dx11_sprite_linear_softening) &&
           create_filter(SpriteFilter::ScaleNxPlus, dx11_sprite_scale_nx_plus,
                         sizeof dx11_sprite_scale_nx_plus) &&
           create_filter(SpriteFilter::Xbrz, dx11_sprite_xbrz, sizeof dx11_sprite_xbrz) &&
           check(device_->CreateBuffer(&desc, nullptr, &sprite_constants_), "sprite constants");
}

bool Renderer::create_states() {
    // The ISP depth mode is in the same order as D3D11_COMPARISON_FUNC.
    for (unsigned i = 0; i < depth_states_.size(); ++i) {
        D3D11_DEPTH_STENCIL_DESC state{};
        state.DepthEnable = TRUE;
        state.DepthFunc = static_cast<D3D11_COMPARISON_FUNC>(D3D11_COMPARISON_NEVER + (i & 7u));
        state.DepthWriteMask = (i & 8u) ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        if (!check(device_->CreateDepthStencilState(&state, &depth_states_[i]), "depth state"))
            return false;
    }
    for (unsigned i = 0; i < raster_states_.size(); ++i) {
        D3D11_RASTERIZER_DESC desc{};
        desc.FillMode = D3D11_FILL_SOLID;
        desc.CullMode = i < 2 ? D3D11_CULL_NONE : (i == 2 ? D3D11_CULL_FRONT : D3D11_CULL_BACK);
        desc.FrontCounterClockwise = TRUE;
        desc.DepthClipEnable = TRUE;
        if (!check(device_->CreateRasterizerState(&desc, &raster_states_[i]), "rasterizer state"))
            return false;
    }
    return true;
}

ID3D11BlendState* Renderer::blend_state(unsigned src, unsigned dst) {
    auto& state = blend_states_[(src << 3) | dst];
    if (state)
        return state.Get();
    constexpr D3D11_BLEND src_factors[]{D3D11_BLEND_ZERO,       D3D11_BLEND_ONE,
                                        D3D11_BLEND_DEST_COLOR, D3D11_BLEND_INV_DEST_COLOR,
                                        D3D11_BLEND_SRC_ALPHA,  D3D11_BLEND_INV_SRC_ALPHA,
                                        D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_INV_DEST_ALPHA};
    constexpr D3D11_BLEND dst_factors[]{D3D11_BLEND_ZERO,       D3D11_BLEND_ONE,
                                        D3D11_BLEND_SRC_COLOR,  D3D11_BLEND_INV_SRC_COLOR,
                                        D3D11_BLEND_SRC_ALPHA,  D3D11_BLEND_INV_SRC_ALPHA,
                                        D3D11_BLEND_DEST_ALPHA, D3D11_BLEND_INV_DEST_ALPHA};
    D3D11_BLEND_DESC desc{};
    auto& rt = desc.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = src_factors[src];
    rt.DestBlend = dst_factors[dst];
    // D3D11's alpha factors cannot refer to RGB. Use the equivalent alpha component.
    rt.SrcBlendAlpha = src_factors[src == 2 || src == 3 ? src + 4 : src];
    rt.DestBlendAlpha = dst_factors[dst == 2 || dst == 3 ? dst + 2 : dst];
    rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    check(device_->CreateBlendState(&desc, &state), "blend state");
    return state.Get();
}

bool Renderer::resize_target(Target& target, std::uint32_t width, std::uint32_t height) {
    if (target.width == width && target.height == height)
        return true;
    Target next;
    auto desc = texture_desc(width, height);
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (!check(device_->CreateTexture2D(&desc, nullptr, &next.colour), "offscreen colour") ||
        !check(device_->CreateRenderTargetView(next.colour.Get(), nullptr, &next.rtv),
               "offscreen RTV") ||
        !check(device_->CreateShaderResourceView(next.colour.Get(), nullptr, &next.view),
               "offscreen SRV"))
        return false;
    desc.Format = DXGI_FORMAT_D32_FLOAT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ComPtr<ID3D11Texture2D> depth;
    if (!check(device_->CreateTexture2D(&desc, nullptr, &depth), "offscreen depth") ||
        !check(device_->CreateDepthStencilView(depth.Get(), nullptr, &next.depth), "offscreen DSV"))
        return false;
    next.width = width;
    next.height = height;
    target = std::move(next);
    return true;
}

void Renderer::set_memory(std::span<const std::uint8_t> vram, TextureTransform transform) {
    vram_ = vram;
    transform_ = std::move(transform);
}

bool Renderer::set_palette(const std::uint32_t* words, PaletteFormat format) {
    std::array<std::uint32_t, 1024> next{};
    unpack_palette(words, format, next.data());
    if (next == palette_)
        return false;
    for (auto& [key, entry] : textures_) {
        const auto& info = entry.info;
        if (info.indexed()) {
            const auto count = info.format == PixelFormat::Palette4 ? 16u : 256u;
            const auto* old = palette_.data() + info.palette_base;
            if (!std::equal(old, old + count, next.data() + info.palette_base))
                entry.dirty = true;
        }
    }
    palette_ = next;
    return true;
}

void Renderer::invalidate_range(std::uint32_t begin, std::uint32_t end) {
    for (auto& [key, entry] : textures_) {
        const auto bytes = entry.info.size_bytes();
        if (bytes && entry.info.address < end && begin < entry.info.address + bytes) {
            entry.dirty = true;
            ++overwritten;
        }
    }
}

ID3D11SamplerState* Renderer::sampler(std::uint32_t tsp, bool tiled) {
    const auto key = tsp_sampler_key(tsp) | (tiled ? 64u : 0u);
    auto& state = samplers_[key];
    if (!state) {
        D3D11_SAMPLER_DESC desc{};
        desc.Filter = tsp_filter_mode(tsp) ? D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT
                                           : D3D11_FILTER_MIN_MAG_MIP_POINT;
        desc.AddressU = address_mode(tsp_clamp_u(tsp) != 0, tsp_flip_u(tsp) != 0, tiled);
        desc.AddressV = address_mode(tsp_clamp_v(tsp) != 0, tsp_flip_v(tsp) != 0, tiled);
        desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        desc.MaxLOD = D3D11_FLOAT32_MAX;
        check(device_->CreateSamplerState(&desc, &state), "texture sampler");
    }
    return state.Get();
}

Renderer::Binding Renderer::texture(std::uint32_t tcw, std::uint32_t tsp, bool tiled) {
    auto [it, inserted] = textures_.try_emplace(SpriteAtlas::key(tcw, tsp));
    auto& entry = it->second;
    if (inserted && !describe_texture(tcw, tsp, 0, entry.info)) {
        entry.dirty = false;
        ++failed;
    }
    if (entry.dirty) {
        entry.dirty = false;
        const auto& info = entry.info;
        const auto hash = texture_content_hash(info, vram_.data(), vram_.size(), palette_.data());
        if (!entry.image || hash != entry.hash) {
            if (!decode_texture(info, vram_.data(), vram_.size(), palette_.data(),
                                decoded_pixels_)) {
                ++failed;
                return {};
            }
            if (transform_)
                transform_(info, hash, decoded_pixels_);
            if (entry.image) {
                context_->UpdateSubresource(entry.image.Get(), 0, nullptr, decoded_pixels_.data(),
                                            info.width * 4u, 0);
            } else {
                auto desc = texture_desc(info.width, info.height);
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                const D3D11_SUBRESOURCE_DATA data{decoded_pixels_.data(), info.width * 4u, 0};
                if (!check(device_->CreateTexture2D(&desc, &data, &entry.image), "guest texture") ||
                    !check(
                        device_->CreateShaderResourceView(entry.image.Get(), nullptr, &entry.view),
                        "guest texture SRV"))
                    return {};
            }
            entry.hash = hash;
            ++decoded;
        }
    }
    return {entry.view.Get(), tiled, entry.hash};
}

bool Renderer::prepare_textures(const Frame& frame) {
    bindings_.clear();
    if (textures_.size() >= 8192)
        textures_.clear();
    // Filtered quads already have a GPU image. Another quad may still need
    // the same source texture for an unfiltered draw or a failed filter.
    atlas_.prepare(frame, vram_, palette_, transform_,
                   [&](const Polygon& p) { return frame_sprites_.contains(p.first); });
    constexpr UINT side = SpriteAtlas::kSide;
    for (std::size_t i = 0; i < atlas_.page_count(); ++i) {
        if (i == atlas_pages_.size()) {
            auto desc = texture_desc(side, side);
            desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            AtlasPage page;
            if (!check(device_->CreateTexture2D(&desc, nullptr, &page.image), "sprite atlas") ||
                !check(device_->CreateShaderResourceView(page.image.Get(), nullptr, &page.view),
                       "sprite atlas SRV"))
                return false;
            atlas_pages_.push_back(std::move(page));
        }
        context_->UpdateSubresource(atlas_pages_[i].image.Get(), 0, nullptr, atlas_.page(i).data(),
                                    side * 4u, 0);
    }
    for (const auto& [key, entry] : atlas_.entries()) {
        if (entry.packed()) {
            bindings_[key] = {atlas_pages_[entry.page].view.Get(), false, entry.hash, entry.tile};
            ++decoded;
        } else {
            bindings_[key] = texture(entry.tcw, entry.tsp, entry.tiled);
        }
    }
    return true;
}

std::uint64_t Renderer::texture_hash(const Polygon& polygon) const {
    const auto it = bindings_.find(SpriteAtlas::key(polygon));
    return it != bindings_.end() && it->second.view ? it->second.hash : 0;
}

bool Renderer::update_vertices(std::span<const Vertex> vertices) {
    if (vertices.size_bytes() > vertex_capacity_) {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = static_cast<UINT>(std::max(vertices.size_bytes(), vertex_capacity_ * 2));
        desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        vertices_.Reset();
        if (!check(device_->CreateBuffer(&desc, nullptr, &vertices_), "vertex buffer"))
            return false;
        vertex_capacity_ = desc.ByteWidth;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (!check(context_->Map(vertices_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped),
               "map vertices"))
        return false;
    std::memcpy(mapped.pData, vertices.data(), vertices.size_bytes());
    context_->Unmap(vertices_.Get(), 0);
    return true;
}

void Renderer::set_sprite_filter(SpriteFilter filter, unsigned scale) {
    const bool reset_after_limit = sprite_cache_full_;
    if (scale && (sprite_cache_.level != scale || sprite_filter_ != filter || reset_after_limit)) {
        scaled_sprites_.clear();
        sprite_cache_ = {};
        sprite_cache_full_ = false;
    }
    sprite_scale_ = scale;
    if (!scale)
        return;
    sprite_filter_ = filter;
    sprite_cache_.level = scale;
    sprite_cache_.start_bytes = sprite_cache_.bytes;
    sprite_cache_.byte_limit = sprite_byte_limit(scale);
    sprite_cache_.entry_limit = kMaxSpriteImages;
    sprite_cache_.reset_after_limit = reset_after_limit;
}

SpriteScaleResult Renderer::scale_sprite(std::uint64_t key, unsigned width, unsigned height,
                                         std::span<const std::uint32_t> pixels) {
    if (scaled_sprites_.contains(key))
        return {true};
    const std::size_t bytes = pixels.size_bytes() * sprite_scale_ * sprite_scale_;
    if (bytes > sprite_cache_.byte_limit)
        return {false, SpriteFallback::ImageTooLarge, bytes};
    if (scaled_sprites_.size() >= kMaxSpriteImages) {
        sprite_cache_full_ = true;
        return {false, SpriteFallback::CacheEntryLimit, bytes};
    }
    if (sprite_cache_.bytes + bytes > sprite_cache_.byte_limit) {
        sprite_cache_full_ = true;
        return {false, SpriteFallback::CacheByteLimit, bytes};
    }

    if (sprite_source_capacity_ < pixels.size_bytes()) {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth =
            static_cast<UINT>(std::max(pixels.size_bytes(), sprite_source_capacity_ * 2));
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        desc.StructureByteStride = sizeof(std::uint32_t);
        ComPtr<ID3D11Buffer> buffer;
        ComPtr<ID3D11ShaderResourceView> view;
        D3D11_SHADER_RESOURCE_VIEW_DESC view_desc{};
        view_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        view_desc.Buffer.NumElements = desc.ByteWidth / desc.StructureByteStride;
        if (FAILED(device_->CreateBuffer(&desc, nullptr, &buffer)) ||
            FAILED(device_->CreateShaderResourceView(buffer.Get(), &view_desc, &view)))
            return {false, SpriteFallback::StagingAllocation, bytes};
        sprite_source_ = std::move(buffer);
        sprite_source_view_ = std::move(view);
        sprite_source_capacity_ = desc.ByteWidth;
    }

    auto desc = texture_desc(width * sprite_scale_, height * sprite_scale_);
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Texture2D> image;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &image)))
        return {false, SpriteFallback::ImageAllocation, bytes};
    ComPtr<ID3D11UnorderedAccessView> uav;
    if (FAILED(device_->CreateUnorderedAccessView(image.Get(), nullptr, &uav)))
        return {false, SpriteFallback::ComputeDescriptor, bytes};
    ComPtr<ID3D11ShaderResourceView> view;
    if (FAILED(device_->CreateShaderResourceView(image.Get(), nullptr, &view)))
        return {false, SpriteFallback::SampledDescriptor, bytes};

    const D3D11_BOX source_range{0, 0, 0, static_cast<UINT>(pixels.size_bytes()), 1, 1};
    context_->UpdateSubresource(sprite_source_.Get(), 0, &source_range, pixels.data(), 0, 0);
    const std::uint32_t constants[] = {width, height, sprite_scale_, 0};
    context_->UpdateSubresource(sprite_constants_.Get(), 0, nullptr, constants, 0, 0);
    context_->CSSetShader(sprite_shaders_[static_cast<unsigned>(sprite_filter_)].Get(), nullptr, 0);
    context_->CSSetConstantBuffers(0, 1, sprite_constants_.GetAddressOf());
    context_->CSSetShaderResources(0, 1, sprite_source_view_.GetAddressOf());
    context_->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr);
    context_->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    ID3D11UnorderedAccessView* empty_uav = nullptr;
    context_->CSSetUnorderedAccessViews(0, 1, &empty_uav, nullptr);

    scaled_sprites_.emplace(key, std::move(view));
    sprite_cache_.bytes += bytes;
    sprite_cache_.entries = scaled_sprites_.size();
    ++sprite_cache_.uploads;
    return {true};
}

void Renderer::prepare_filtered_sprites(const Frame& frame) {
    frame_sprites_.clear();
    sprite_fallbacks_.clear();
    if (!sprite_scale_)
        return;
    prepare_sprite_tiles(
        frame, vram_, palette_,
        {
            [&](std::uint64_t key, unsigned width, unsigned height,
                std::span<const std::uint32_t> pixels) {
                return scale_sprite(key, width, height, pixels);
            },
            [&](std::uint32_t vertex, std::uint64_t key, const SpriteRegion& region) {
                frame_sprites_.emplace(vertex,
                                       SpriteBinding{scaled_sprites_.at(key).Get(), region});
            },
            [&](const SpriteFallbackDraw& draw) { sprite_fallbacks_.push_back(draw); },
        });
    ID3D11ShaderResourceView* empty = nullptr;
    context_->CSSetShaderResources(0, 1, &empty);
}

bool Renderer::render(Target& target, Frame& frame, float alpha_ref, const FogSettings& fog,
                      float integer_texture_step, const std::function<void()>& textures_ready) {
    ID3D11ShaderResourceView* empty = nullptr;
    context_->PSSetShaderResources(0, 1, &empty);
    prepare_filtered_sprites(frame);
    const bool premultiplied = sprite_filter_ == SpriteFilter::Xbrz;
    auto* sprite_sampler =
        frame_sprites_.empty() ? nullptr : sampler(premultiplied ? 1u << 13 : 0u, false);
    if (!sprite_sampler)
        frame_sprites_.clear();
    if (!prepare_textures(frame))
        return false;
    if (textures_ready)
        textures_ready();
    context_->OMSetRenderTargets(1, target.rtv.GetAddressOf(), target.depth.Get());
    context_->ClearRenderTargetView(target.rtv.Get(), kBlack);
    context_->ClearDepthStencilView(target.depth.Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);
    if (frame.vertices.empty())
        return true;
    std::span<const Vertex> vertices = frame.vertices;
    if (!frame_sprites_.empty()) {
        filtered_vertices_ = frame.vertices;
        for (const auto& [first, binding] : frame_sprites_) {
            const auto& region = binding.region;
            for (unsigned corner = 0; corner < 4; ++corner) {
                auto& vertex = filtered_vertices_[first + corner];
                vertex.u = (corner & 2u) ? region.u1 : region.u0;
                vertex.v = (corner & 1u) ? region.v1 : region.v0;
            }
        }
        vertices = filtered_vertices_;
    }
    if (!update_vertices(vertices))
        return false;
    const D3D11_VIEWPORT viewport{
        0, 0, static_cast<float>(target.width), static_cast<float>(target.height), 0, 1};
    context_->RSSetViewports(1, &viewport);
    context_->IASetInputLayout(input_layout_.Get());
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    constexpr UINT stride = sizeof(Vertex), offset = 0;
    context_->IASetVertexBuffers(0, 1, vertices_.GetAddressOf(), &stride, &offset);
    context_->VSSetShader(geometry_vs_.Get(), nullptr, 0);
    context_->PSSetShader(geometry_ps_.Get(), nullptr, 0);

    FrameConstants constants{};
    constants.scale[0] = 2.0f / 640.0f;
    constants.scale[1] = -2.0f / 480.0f;
    constants.offset[0] = -1.0f;
    constants.offset[1] = 1.0f;
    unpack_rgba(fog.table_colour, constants.table_colour);
    unpack_rgba(fog.vertex_colour, constants.vertex_colour);
    unpack_rgba(fog.clamp_min, constants.clamp_min);
    unpack_rgba(fog.clamp_max, constants.clamp_max);
    std::swap(constants.clamp_min[0], constants.clamp_min[2]);
    std::swap(constants.clamp_max[0], constants.clamp_max[2]);
    constants.fog_params[0] = fog.density;
    for (unsigned i = 0; i < fog.factor.size(); ++i) {
        constants.table[i / 2][(i & 1u) * 2] = static_cast<float>(fog.factor[i]) / 255.0f;
        constants.table[i / 2][(i & 1u) * 2 + 1] = static_cast<float>(fog.delta[i]) / 255.0f;
    }
    context_->UpdateSubresource(frame_constants_.Get(), 0, nullptr, &constants, 0, 0);
    ID3D11Buffer* buffers[] = {frame_constants_.Get(), draw_constants_.Get()};
    context_->VSSetConstantBuffers(0, 2, buffers);
    context_->PSSetConstantBuffers(0, 2, buffers);

    std::vector<DrawItem> items;
    items.reserve(frame.polygon_count());
    for (const auto list : {ListType::Opaque, ListType::PunchThrough, ListType::Translucent}) {
        const auto first = items.size();
        for (const auto& p : frame.lists[static_cast<unsigned>(list)]) {
            float depth = 0;
            if (list == ListType::Translucent)
                for (const auto& v : std::span(frame.vertices).subspan(p.first, p.count))
                    depth = std::max(depth, v.z);
            items.push_back(
                {&p, depth, list == ListType::Translucent, list == ListType::PunchThrough});
        }
        if (list == ListType::Translucent)
            std::stable_sort(
                items.begin() + static_cast<std::ptrdiff_t>(first), items.end(),
                [](const DrawItem& a, const DrawItem& b) { return a.depth < b.depth; });
    }
    ID3D11DepthStencilState* bound_depth = nullptr;
    ID3D11RasterizerState* bound_raster = nullptr;
    ID3D11BlendState* bound_blend = nullptr;
    ID3D11ShaderResourceView* bound_texture = nullptr;
    ID3D11SamplerState* bound_sampler = nullptr;
    DrawConstants last_draw{};
    bool first_draw = true;
    for (const auto& item : items) {
        const auto& p = *item.polygon;
        const bool write_depth = !item.translucent && (p.isp & (1u << 26)) == 0;
        auto* depth = depth_states_[(p.isp >> 29) | (write_depth ? 8u : 0u)].Get();
        auto* raster = raster_states_[(p.isp >> 27) & 3u].Get();
        auto* blend =
            item.translucent ? blend_state(tsp_src_instr(p.tsp), tsp_dst_instr(p.tsp)) : nullptr;
        if (depth != bound_depth) {
            context_->OMSetDepthStencilState(depth, 0);
            bound_depth = depth;
        }
        if (raster != bound_raster) {
            context_->RSSetState(raster);
            bound_raster = raster;
        }
        if (first_draw || blend != bound_blend) {
            context_->OMSetBlendState(blend, nullptr, 0xffffffffu);
            bound_blend = blend;
        }
        Binding binding;
        ID3D11SamplerState* draw_sampler = nullptr;
        const auto sprite = frame_sprites_.find(p.first);
        if (sprite != frame_sprites_.end()) {
            binding.view = sprite->second.view;
            draw_sampler = sprite_sampler;
        } else if (p.pcw & 8u) {
            if (const auto it = bindings_.find(SpriteAtlas::key(p)); it != bindings_.end()) {
                binding = it->second;
                draw_sampler = sampler(p.tsp, binding.tiled);
            }
        }
        if (binding.view != bound_texture) {
            context_->PSSetShaderResources(0, 1, &binding.view);
            bound_texture = binding.view;
        }
        if (draw_sampler != bound_sampler) {
            context_->PSSetSamplers(0, 1, &draw_sampler);
            bound_sampler = draw_sampler;
        }
        DrawConstants draw{};
        draw.mode = tsp_shading_instruction(p.tsp) | (tsp_fog_control(p.tsp) << 7);
        draw.mode |= binding.view ? 4u : 0u;
        draw.mode |= tsp_ignore_texture_alpha(p.tsp) ? 8u : 0u;
        draw.mode |= (p.pcw & 4u) ? 16u : 0u;
        draw.mode |= item.punch_through ? 32u : 0u;
        draw.mode |= tsp_use_alpha(p.tsp) ? 64u : 0u;
        draw.mode |= tsp_colour_clamp(p.tsp) ? 512u : 0u;
        draw.clip_mode = p.tile_clip;
        draw.clip[0] = p.clip_x0;
        draw.clip[1] = p.clip_y0;
        draw.clip[2] = p.clip_x1;
        draw.clip[3] = p.clip_y1;
        draw.alpha_ref = alpha_ref;
        draw.sprite_tile = binding.tile;
        if (binding.tile[3] > 0.0f && !tsp_filter_mode(p.tsp))
            draw.mode |= 4096u;
        if (sprite != frame_sprites_.end()) {
            const auto& region = sprite->second.region;
            if (premultiplied)
                draw.mode |= 1024u;
            if (std::ranges::any_of(region.skip_texels, [](auto bits) { return bits != 0; })) {
                draw.mode |= 2048u;
                draw.texture_uv_bounds[0] = region.u0;
                draw.texture_uv_bounds[1] = region.v0;
                draw.texture_uv_bounds[2] = region.u1;
                draw.texture_uv_bounds[3] = region.v1;
                draw.sprite_skip = region.skip_texels;
            }
        } else if (binding.view && !p.sprite_group && integer_texture_step > 0.0f) {
            draw.texture_step = integer_texture_step;
            auto& bounds = draw.texture_uv_bounds;
            const auto polygon = vertices.subspan(p.first, p.count);
            bounds[0] = bounds[2] = polygon.front().u;
            bounds[1] = bounds[3] = polygon.front().v;
            for (const auto& v : polygon) {
                bounds[0] = std::min(bounds[0], v.u);
                bounds[1] = std::min(bounds[1], v.v);
                bounds[2] = std::max(bounds[2], v.u);
                bounds[3] = std::max(bounds[3], v.v);
            }
        }
        if (first_draw || std::memcmp(&draw, &last_draw, sizeof draw) != 0) {
            context_->UpdateSubresource(draw_constants_.Get(), 0, nullptr, &draw, 0, 0);
            last_draw = draw;
        }
        first_draw = false;
        context_->Draw(p.count, p.first);
    }
    return true;
}

bool Renderer::begin_present(std::uint32_t width, std::uint32_t height) {
    if (!width || !height)
        return false;
    if (width_ != width || height_ != height || !back_rtv_) {
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        back_rtv_.Reset();
        back_buffer_.Reset();
        if (!check(
                swapchain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN,
                                          allow_tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u),
                "ResizeBuffers") ||
            !check(swapchain_->GetBuffer(0, IID_PPV_ARGS(&back_buffer_)), "swapchain buffer") ||
            !check(device_->CreateRenderTargetView(back_buffer_.Get(), nullptr, &back_rtv_),
                   "backbuffer RTV"))
            return false;
        width_ = width;
        height_ = height;
    }
    const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(width_), static_cast<float>(height_),
                                  0, 1};
    context_->RSSetViewports(1, &viewport);
    context_->OMSetRenderTargets(1, back_rtv_.GetAddressOf(), nullptr);
    context_->ClearRenderTargetView(back_rtv_.Get(), kBlack);
    return true;
}

void Renderer::present_image(const Target* target, const std::uint32_t* pixels, std::uint32_t width,
                             std::uint32_t height, PresentationOptions presentation, bool smooth) {
    if (!target && pixels) {
        if (!resize_target(uploaded_, width, height))
            return;
        context_->UpdateSubresource(uploaded_.colour.Get(), 0, nullptr, pixels, width * 4u, 0);
        target = &uploaded_;
    }
    if (!target)
        return;
    const auto rect = presentation.viewport(width_, height_);
    if (!rect.width || !rect.height)
        return;
    const float crop = presentation.crop_448p ? 16.0f / 480.0f : 0.0f;
    const D3D11_VIEWPORT viewport{static_cast<float>(rect.x),
                                  static_cast<float>(rect.y),
                                  static_cast<float>(rect.width),
                                  static_cast<float>(rect.height),
                                  0,
                                  1};
    context_->RSSetViewports(1, &viewport);
    context_->RSSetState(raster_states_[0].Get());
    context_->OMSetDepthStencilState(nullptr, 0);
    context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(present_vs_.Get(), nullptr, 0);
    context_->PSSetShader(present_ps_.Get(), nullptr, 0);
    FrameConstants frame{};
    frame.scale[0] = 1.0f / static_cast<float>(width);
    frame.scale[1] = 1.0f / static_cast<float>(height);
    context_->UpdateSubresource(frame_constants_.Get(), 0, nullptr, &frame, 0, 0);
    const float taps_x = static_cast<float>(width) / static_cast<float>(rect.width);
    const float taps_y =
        static_cast<float>(height) * (1.0f - 2.0f * crop) / static_cast<float>(rect.height);
    const DrawConstants draw{
        {0, crop, 1, 1.0f - crop},
        static_cast<unsigned>(std::clamp(std::ceil(taps_x - 0.05f), 1.0f, 4.0f)),
        static_cast<unsigned>(std::clamp(std::ceil(taps_y - 0.05f), 1.0f, 4.0f)),
        0,
        0,
        {},
        {}};
    context_->UpdateSubresource(draw_constants_.Get(), 0, nullptr, &draw, 0, 0);
    ID3D11Buffer* buffers[] = {frame_constants_.Get(), draw_constants_.Get()};
    context_->VSSetConstantBuffers(0, 2, buffers);
    context_->PSSetConstantBuffers(0, 2, buffers);
    const auto effective_height = presentation.crop_448p ? height * 448u / 480u : height;
    const bool integer = !smooth && rect.width % width == 0 && effective_height > 0 &&
                         rect.height % effective_height == 0;
    auto* present_sampler = sampler(integer ? 0u : 1u << 13, false);
    context_->PSSetSamplers(0, 1, &present_sampler);
    context_->PSSetShaderResources(0, 1, target->view.GetAddressOf());
    context_->Draw(3, 0);
    ID3D11ShaderResourceView* empty = nullptr;
    context_->PSSetShaderResources(0, 1, &empty);
}

bool Renderer::end_present(bool capture) {
    if (capture && read_texture(back_buffer_.Get(), presented_pixels_)) {
        presented_width_ = width_;
        presented_height_ = height_;
    }
    return check(
        swapchain_->Present(vsync_ ? 1u : 0u, allow_tearing_ ? DXGI_PRESENT_ALLOW_TEARING : 0u),
        "Present");
}

bool Renderer::read_texture(ID3D11Texture2D* texture, std::vector<std::uint32_t>& pixels) {
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC staging{};
    if (read_buffer_)
        read_buffer_->GetDesc(&staging);
    if (staging.Width != desc.Width || staging.Height != desc.Height) {
        staging = texture_desc(desc.Width, desc.Height);
        staging.Usage = D3D11_USAGE_STAGING;
        staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        read_buffer_.Reset();
        if (!check(device_->CreateTexture2D(&staging, nullptr, &read_buffer_), "readback texture"))
            return false;
    }
    context_->CopyResource(read_buffer_.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE data{};
    if (!check(context_->Map(read_buffer_.Get(), 0, D3D11_MAP_READ, 0, &data), "map readback"))
        return false;
    pixels.resize(static_cast<std::size_t>(desc.Width) * desc.Height);
    for (std::uint32_t row = 0; row != desc.Height; ++row)
        std::memcpy(pixels.data() + static_cast<std::size_t>(row) * desc.Width,
                    static_cast<const std::uint8_t*>(data.pData) +
                        static_cast<std::size_t>(row) * data.RowPitch,
                    desc.Width * sizeof(std::uint32_t));
    context_->Unmap(read_buffer_.Get(), 0);
    return true;
}

bool Renderer::readback(const Target& target, std::vector<std::uint32_t>& pixels) {
    return read_texture(target.colour.Get(), pixels);
}

bool Renderer::read_presented(std::vector<std::uint8_t>& rgb, std::uint32_t& width,
                              std::uint32_t& height) const {
    if (presented_pixels_.empty())
        return false;
    width = presented_width_;
    height = presented_height_;
    rgb.resize(presented_pixels_.size() * 3);
    auto* out = rgb.data();
    for (const auto px : presented_pixels_) {
        *out++ = static_cast<std::uint8_t>(px);
        *out++ = static_cast<std::uint8_t>(px >> 8);
        *out++ = static_cast<std::uint8_t>(px >> 16);
    }
    return true;
}

}  // namespace dream::render::dx11
