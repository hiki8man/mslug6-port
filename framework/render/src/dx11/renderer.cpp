#include "dream/render/dx11/renderer.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string_view>
#include <utility>

#include "dream/render/presentation.h"
#include "dream/render/tsp.h"

#include "../d3d_runtime.h"
#include "dx11_atlas_pixel.h"
#include "dx11_atlas_vertex.h"
#include "dx11_composite_vertex.h"
#include "dx11_copy_depth.h"
#include "dx11_geometry_pixel.h"
#include "dx11_geometry_vertex.h"
#include "dx11_present_pixel.h"
#include "dx11_present_vertex.h"
#include "dx11_restore_pixel.h"
#include "dx11_sprite_linear_softening.h"
#include "dx11_sprite_xbrz.h"
#include <SDL3/SDL.h>

namespace dream::render::dx11 {
namespace {

constexpr float kBlack[] = {0, 0, 0, 1};
constexpr DXGI_FORMAT kColourFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
constexpr UINT kAllowTearing = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
constexpr std::size_t kMaxTextures = 8192;
constexpr std::size_t kEvictThreshold = kMaxTextures * 3 / 4;
constexpr std::uint64_t kEvictGraceFrames = 120;
constexpr std::size_t kMaxRoutineEvictions = 8;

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
    std::uint32_t palette_base;
    std::uint32_t palette_padding[3];
};

constexpr D3D11_INPUT_ELEMENT_DESC kLayout[] = {
    {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, x),
     D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, u), D3D11_INPUT_PER_VERTEX_DATA,
     0},
    {"COLOR", 0, kColourFormat, 0, offsetof(Vertex, base), D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"COLOR", 1, kColourFormat, 0, offsetof(Vertex, offset), D3D11_INPUT_PER_VERTEX_DATA, 0},
    {"TEXCOORD", 1, DXGI_FORMAT_R16G16_UINT, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
};
static_assert(sizeof(TileOrigin) == 4);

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

Renderer::~Renderer() {
    if (native_.direct || native_.fallback)
        std::fprintf(stderr, "AW_U4_DX11 direct=%llu vertices=%llu fallback=%llu\n", native_.direct,
                     native_.vertices, native_.fallback);
    if (native_.timings && native_.frames)
        std::fprintf(stderr,
                     "AW_U4_DX11_TIME frames=%llu texture_ns=%llu upload_ns=%llu setup_ns=%llu "
                     "sort_ns=%llu batch_ns=%llu submit_ns=%llu\n",
                     native_.frames, native_.texture_ns, native_.upload_ns, native_.setup_ns,
                     native_.sort_ns, native_.batch_ns, native_.submit_ns);
    if (batch_stats_)
        std::fprintf(
            stderr, "dx11 batches: frames=%llu strips=%llu draws=%llu atlas_runs=%llu\n",
            static_cast<unsigned long long>(frames_), static_cast<unsigned long long>(strips_),
            static_cast<unsigned long long>(draws_), static_cast<unsigned long long>(atlas_runs_));
}

bool Renderer::check(HRESULT result, const char* operation) {
    if (SUCCEEDED(result))
        return true;
    char code[16]{};
    std::snprintf(code, sizeof code, "0x%08lx", static_cast<unsigned long>(result));
    error_ = std::string(operation) + " failed (" + code + ')';
    return false;
}

bool Renderer::create(SDL_Window* window, bool vsync, bool validation) {
    const auto mode = batch_mode(batch_mode_, std::getenv("AW_DX11_BATCH"));
    if (!mode)
        std::fprintf(stderr, "Invalid AW_DX11_BATCH (expected off, strict or atlas), using off\n");
    batch_mode_ = mode.value_or(BatchMode::Off);
    if (const auto* value = std::getenv("AW_DX11_BATCH_STATS"))
        batch_stats_ = std::string_view(value) == "1";
    if (const auto* value = std::getenv("AW_U4_TIMINGS"))
        native_.timings = std::string_view(value) == "1";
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
    const UINT flags = validation ? static_cast<UINT>(D3D11_CREATE_DEVICE_DEBUG) : 0u;
    if (!check(create_device(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, &level, 1,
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
    ComPtr<IDXGIDevice1> dxgi1;
    if (SUCCEEDED(dxgi.As(&dxgi1)))
        dxgi1->SetMaximumFrameLatency(1);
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
        desc.Flags = allow_tearing_ ? kAllowTearing : 0u;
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
    constexpr std::array<DXGI_FORMAT, 3> kNative16Candidates{
        DXGI_FORMAT_B5G5R5A1_UNORM,
        DXGI_FORMAT_B5G6R5_UNORM,
        DXGI_FORMAT_B4G4R4A4_UNORM,
    };
    constexpr UINT kNative16Required =
        D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
    native16_formats_.fill(DXGI_FORMAT_UNKNOWN);
    for (std::size_t i = 0; i < kNative16Candidates.size(); ++i) {
        UINT support = 0;
        if (SUCCEEDED(device_->CheckFormatSupport(kNative16Candidates[i], &support)) &&
            (support & kNative16Required) == kNative16Required)
            native16_formats_[i] = kNative16Candidates[i];
    }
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
    if (!check(device_->CreateInputLayout(kLayout, ARRAYSIZE(kLayout) - 1, dx11_geometry_vertex,
                                          sizeof dx11_geometry_vertex, &input_layout_),
               "geometry input layout"))
        return false;
    D3D11_BUFFER_DESC desc{};
    desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    desc.ByteWidth = sizeof(FrameConstants);
    if (!check(device_->CreateBuffer(&desc, nullptr, &frame_constants_), "frame constants"))
        return false;
    desc.ByteWidth = sizeof(DrawConstants);
    return check(device_->CreateBuffer(&desc, nullptr, &draw_constants_), "draw constants");
}

bool Renderer::create_atlas_shaders() {
    return check(device_->CreateVertexShader(dx11_atlas_vertex, sizeof dx11_atlas_vertex, nullptr,
                                             &atlas_vs_),
                 "atlas vertex shader") &&
           check(device_->CreatePixelShader(dx11_atlas_pixel, sizeof dx11_atlas_pixel, nullptr,
                                            &atlas_ps_),
                 "atlas pixel shader") &&
           check(device_->CreateInputLayout(kLayout, ARRAYSIZE(kLayout), dx11_atlas_vertex,
                                            sizeof dx11_atlas_vertex, &atlas_layout_),
                 "atlas layout");
}

bool Renderer::ensure_sprite_pipeline(SpriteFilter filter) {
    if (filter != SpriteFilter::LinearSoftening && filter != SpriteFilter::Xbrz)
        return false;
    if (!sprite_constants_) {
        D3D11_BUFFER_DESC desc{};
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        desc.ByteWidth = 16;
        if (!check(device_->CreateBuffer(&desc, nullptr, &sprite_constants_), "sprite constants"))
            return false;
    }
    const bool xbrz = filter == SpriteFilter::Xbrz;
    auto& shader = xbrz ? xbrz_shader_ : linear_shader_;
    if (!shader) {
        const auto* bytecode = xbrz ? dx11_sprite_xbrz : dx11_sprite_linear_softening;
        const auto size = xbrz ? sizeof dx11_sprite_xbrz : sizeof dx11_sprite_linear_softening;
        if (!check(device_->CreateComputeShader(bytecode, size, nullptr, &shader),
                   "sprite compute shader"))
            return false;
    }
    return true;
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
    // Only the guest-resolution pass exports depth to the high-resolution target.
    const bool readable = &target == &base_layer_;
    desc.Format = readable ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_D32_FLOAT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (readable)
        desc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> depth;
    D3D11_DEPTH_STENCIL_VIEW_DESC dsv{};
    dsv.Format = DXGI_FORMAT_D32_FLOAT;
    dsv.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    if (!check(device_->CreateTexture2D(&desc, nullptr, &depth), "offscreen depth") ||
        !check(device_->CreateDepthStencilView(depth.Get(), &dsv, &next.depth), "offscreen DSV"))
        return false;
    if (readable) {
        D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R32_FLOAT;
        srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srv.Texture2D.MipLevels = 1;
        if (!check(device_->CreateShaderResourceView(depth.Get(), &srv, &base_depth_),
                   "composite depth SRV"))
            return false;
    }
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
        if (entry.gpu_palette)
            continue;
        const auto& info = entry.info;
        if (info.indexed()) {
            const auto count = info.format == PixelFormat::Palette4 ? 16u : 256u;
            const auto* old = palette_.data() + info.palette_base;
            if (!std::equal(old, old + count, next.data() + info.palette_base))
                entry.dirty = true;
        }
    }
    palette_ = next;
    palette_dirty_ = true;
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

void Renderer::evict_textures(std::size_t target, bool force) {
    if (textures_.empty() || target == 0)
        return;
    if (!force) {
        std::vector<std::uint64_t> stale;
        stale.reserve(target);
        const bool over_threshold = textures_.size() > kEvictThreshold;
        for (const auto& [key, entry] : textures_) {
            if (frame_index_ >= entry.last_used_frame + kEvictGraceFrames &&
                (over_threshold || entry.dirty)) {
                stale.push_back(key);
                if (stale.size() >= target)
                    break;
            }
        }
        for (const auto key : stale) textures_.erase(key);
        return;
    }
    std::vector<std::pair<std::uint64_t, std::uint64_t>> candidates;
    candidates.reserve(textures_.size());
    for (const auto& [key, entry] : textures_) {
        if (entry.last_used_frame < frame_index_)
            candidates.emplace_back(entry.last_used_frame, key);
    }
    if (candidates.size() > target) {
        std::nth_element(candidates.begin(),
                         candidates.begin() + static_cast<std::ptrdiff_t>(target),
                         candidates.end());
        candidates.resize(target);
    }
    for (const auto& [used, key] : candidates) {
        (void)used;
        textures_.erase(key);
    }
}

Renderer::Binding Renderer::texture(const SpriteAtlas::Entry& source) {
    const bool gpu_pal = source.use_gpu_palette();
    const DXGI_FORMAT native16_fmt =
        (!gpu_pal && source.valid && is_native_16bit_eligible(source.info, source.needs_transform))
            ? native16_formats_[static_cast<unsigned>(source.info.format)]
            : DXGI_FORMAT_UNKNOWN;
    const bool native16 = native16_fmt != DXGI_FORMAT_UNKNOWN;
    const auto key = gpu_pal ? gpu_palette_cache_key(source.tcw, source.tsp, source.info.stride)
                             : source.cache_key();
    auto it = textures_.find(key);
    if (it == textures_.end()) {
        if (textures_.size() >= kMaxTextures)
            evict_textures(256, true);
        it = textures_.emplace(key, Texture{}).first;
        it->second.info = source.info;
        it->second.gpu_palette = gpu_pal;
        it->second.native16 = native16;
        if (!source.valid) {
            it->second.dirty = false;
            ++failed;
        }
    }
    auto& entry = it->second;
    entry.last_used_frame = frame_index_;
    if (entry.dirty) {
        entry.dirty = false;
        const auto& info = entry.info;
        const auto hash = entry.gpu_palette ? texture_index_hash(info, vram_.data(), vram_.size())
                                            : texture_content_hash(info, vram_.data(), vram_.size(),
                                                                   palette_.data());
        if (!entry.image || hash != entry.hash) {
            const bool decoded_ok =
                entry.gpu_palette
                    ? decode_palette_indices(info, vram_.data(), vram_.size(), decoded_indices_)
                    : (entry.native16
                           ? decode_texture_16bit(info, vram_.data(), vram_.size(), decoded_16bit_)
                           : decode_texture(info, vram_.data(), vram_.size(), palette_.data(),
                                            decoded_pixels_));
            if (!decoded_ok) {
                ++failed;
                return {};
            }
            if (source.needs_transform)
                transform_.apply(info, hash, decoded_pixels_);
            const void* src =
                entry.gpu_palette
                    ? static_cast<const void*>(decoded_indices_.data())
                    : (entry.native16 ? static_cast<const void*>(decoded_16bit_.data())
                                      : static_cast<const void*>(decoded_pixels_.data()));
            const UINT pitch = entry.gpu_palette
                                   ? info.width
                                   : (entry.native16 ? info.width * 2u : info.width * 4u);
            if (entry.image) {
                context_->UpdateSubresource(entry.image.Get(), 0, nullptr, src, pitch, 0);
            } else {
                auto desc = texture_desc(info.width, info.height);
                if (entry.gpu_palette)
                    desc.Format = DXGI_FORMAT_R8_UNORM;
                else if (entry.native16)
                    desc.Format = native16_fmt;
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                const D3D11_SUBRESOURCE_DATA data{src, pitch, 0};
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
    return {entry.view.Get(), source.tiled, entry.gpu_palette, entry.hash, key};
}

bool Renderer::prepare_textures(const Frame& frame) {
    ++frame_index_;
    bindings_.clear();
    if (textures_.size() > kEvictThreshold || ((frame_index_ & 15u) == 0 && !textures_.empty()))
        evict_textures(kMaxRoutineEvictions, false);
    // Filtered quads already have a GPU image. Another quad may still need
    // the same source texture for an unfiltered draw or a failed filter.
    atlas_.prepare(frame, vram_, palette_, transform_, [&](const Polygon& p) {
        return frame_sprites_.contains(p.first) || linear_atlas_.find(p.first) != nullptr;
    });
    constexpr UINT side = SpriteAtlas::kSide;
    static_assert(side == LinearSpriteAtlas::kSide && side == 256);  // pvr_dx11.hlsl
    const auto ensure_page = [&](std::vector<AtlasPage>& pages, std::size_t i) {
        if (i < pages.size())
            return false;
        auto desc = texture_desc(side, side);
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        AtlasPage page;
        if (!check(device_->CreateTexture2D(&desc, nullptr, &page.image), "sprite atlas") ||
            !check(device_->CreateShaderResourceView(page.image.Get(), nullptr, &page.view),
                   "sprite atlas SRV")) {
            error_ = error_.empty() ? "sprite atlas creation failed" : error_;
            return false;
        }
        pages.push_back(std::move(page));
        return true;
    };
    for (std::size_t i = 0; i < atlas_.page_count(); ++i) {
        const bool created = i == atlas_pages_.size();
        if (created && !ensure_page(atlas_pages_, i))
            return false;
        if (created || atlas_.page_dirty(i))
            context_->UpdateSubresource(atlas_pages_[i].image.Get(), 0, nullptr,
                                        atlas_.page(i).data(), side * 4u, 0);
    }
    for (std::size_t i = 0; i < linear_atlas_.page_count(); ++i) {
        if (i == linear_pages_.size() && !ensure_page(linear_pages_, i))
            return false;
        context_->UpdateSubresource(linear_pages_[i].image.Get(), 0, nullptr,
                                    linear_atlas_.page(i).data(), side * 4u, 0);
    }
    for (const auto& [key, entry] : atlas_.entries()) {
        if (entry.packed()) {
            bindings_[key] = {
                atlas_pages_[entry.page].view.Get(), false, false, entry.hash, 0, entry.tile};
            ++decoded;
        } else {
            bindings_[key] = texture(entry);
        }
    }
    return true;
}

std::uint64_t Renderer::texture_hash(const Polygon& polygon) const {
    const auto it = bindings_.find(SpriteAtlas::key(polygon));
    if (it == bindings_.end() || !it->second.view)
        return 0;
    if (!it->second.gpu_palette)
        return it->second.hash;
    const auto tex = textures_.find(it->second.cache_key);
    if (tex == textures_.end())
        return 0;
    TextureInfo info = tex->second.info;
    info.palette_base = palette_base_from_tcw(polygon.tcw, info.format);
    return texture_content_hash(info, vram_.data(), vram_.size(), palette_.data());
}

bool Renderer::update_constants(ID3D11Buffer* buffer, const void* data, std::size_t bytes) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (!check(context_->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped), "map constants"))
        return false;
    std::memcpy(mapped.pData, data, bytes);
    context_->Unmap(buffer, 0);
    return true;
}

bool Renderer::map_stream(StreamBuffer& stream, UINT bind, std::size_t bytes,
                          D3D11_MAPPED_SUBRESOURCE& mapped) {
    if (bytes > stream.capacity) {
        constexpr auto limit = std::numeric_limits<UINT>::max();
        if (bytes > limit)
            return check(E_INVALIDARG, "geometry stream size");
        D3D11_BUFFER_DESC desc{};
        const auto grow = stream.capacity > limit / 2 ? bytes : stream.capacity * 2;
        desc.ByteWidth = static_cast<UINT>(std::max(bytes, grow));
        desc.BindFlags = bind;
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (!check(device_->CreateBuffer(&desc, nullptr, &stream.buffer), "geometry buffer")) {
            stream.capacity = 0;
            return false;
        }
        stream.capacity = desc.ByteWidth;
    }
    return check(context_->Map(stream.buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped),
                 "map geometry");
}

bool Renderer::upload(StreamBuffer& stream, UINT bind, std::span<const std::byte> data) {
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (!map_stream(stream, bind, data.size(), mapped))
        return false;
    std::memcpy(mapped.pData, data.data(), data.size());
    context_->Unmap(stream.buffer.Get(), 0);
    return true;
}

void Renderer::prepare_batches(std::size_t vertex_count, float integer_texture_step,
                               bool split_layers) {
    batch_.plan(items_, vertex_count, batch_mode_, [&](const Polygon& p) -> StripBinding {
        // A failed sprite join still belongs to its high-resolution segment.
        if (split_layers && p.sprite_group)
            return {nullptr, {}, true};
        // The filtered paths may override the SRV, UV bounds or ownership mask per strip.
        if ((!frame_sprites_.empty() && frame_sprites_.contains(p.first)) ||
            (linear_atlas_.size() && linear_atlas_.find(p.first)))
            return {nullptr, {}, true};
        if (!(p.pcw & 8u))
            return {};
        if (!p.sprite_group && integer_texture_step > 0.0f)
            return {nullptr, {}, true};
        if (batch_mode_ == BatchMode::Atlas && atlas_.page_count()) {
            const auto it = bindings_.find(SpriteAtlas::key(p));
            if (it != bindings_.end() && it->second.tile[3] > 0.0f) {
                const auto& b = it->second;
                return {
                    b.view,
                    {static_cast<std::uint16_t>(b.tile[0]), static_cast<std::uint16_t>(b.tile[1])}};
            }
        }
        return {};
    });
    if (batch_.runs.empty())
        return;
    const bool atlas = !batch_.origins.empty();
    if (!upload(indices_, D3D11_BIND_INDEX_BUFFER, std::as_bytes(std::span(batch_.indices))) ||
        (atlas &&
         ((!atlas_layout_ && !create_atlas_shaders()) ||
          !upload(origins_, D3D11_BIND_VERTEX_BUFFER, std::as_bytes(std::span(batch_.origins)))))) {
        // No geometry has been issued yet. The original items and vertex buffer are intact.
        std::fprintf(stderr, "dx11: disabled batching after %s\n", error_.c_str());
        error_.clear();
        batch_.clear();
        batch_mode_ = BatchMode::Off;
        return;
    }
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

    if (sprite_filter_ == SpriteFilter::LinearJoin) {
        auto desc = texture_desc(width, height);
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{pixels.data(), static_cast<UINT>(width * sizeof(std::uint32_t)),
                                    0};
        ComPtr<ID3D11Texture2D> image;
        if (FAILED(device_->CreateTexture2D(&desc, &init, &image)))
            return {false, SpriteFallback::ImageAllocation, bytes};
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(device_->CreateShaderResourceView(image.Get(), nullptr, &view)))
            return {false, SpriteFallback::SampledDescriptor, bytes};
        scaled_sprites_.emplace(key, std::move(view));
        sprite_cache_.bytes += bytes;
        sprite_cache_.entries = scaled_sprites_.size();
        ++sprite_cache_.uploads;
        return {true};
    }

    if (!ensure_sprite_pipeline(sprite_filter_)) {
        sprite_compute_available_ = false;
        return {false, SpriteFallback::NoPipeline, bytes};
    }

    // Use a plain R8G8B8A8_UNORM Texture2D (matching regular guest textures)
    // and unbind CS t0 before updating to avoid legacy Intel StructuredBuffer
    // partial-UpdateSubresource and hazard bugs.
    if (sprite_source_width_ < width || sprite_source_height_ < height) {
        const auto next_width = std::max(width, sprite_source_width_);
        const auto next_height = std::max(height, sprite_source_height_);
        auto source_desc = texture_desc(next_width, next_height);
        source_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> image;
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(device_->CreateTexture2D(&source_desc, nullptr, &image)) ||
            FAILED(device_->CreateShaderResourceView(image.Get(), nullptr, &view)))
            return {false, SpriteFallback::StagingAllocation, bytes};
        sprite_source_ = std::move(image);
        sprite_source_view_ = std::move(view);
        sprite_source_width_ = next_width;
        sprite_source_height_ = next_height;
        sprite_source_dirty_ = true;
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

    if (sprite_cs_bound_ && !sprite_source_dirty_) {
        ID3D11ShaderResourceView* empty = nullptr;
        context_->CSSetShaderResources(0, 1, &empty);
        sprite_source_dirty_ = true;
    }
    const D3D11_BOX source_box{0, 0, 0, width, height, 1};
    const bool full_source = width == sprite_source_width_ && height == sprite_source_height_;
    context_->UpdateSubresource(sprite_source_.Get(), 0, full_source ? nullptr : &source_box,
                                pixels.data(), width * 4u, 0);
    const std::uint32_t constants[] = {width, height, sprite_scale_, 0};
    if (!update_constants(sprite_constants_.Get(), constants, sizeof constants))
        return {false, SpriteFallback::StagingAllocation, bytes};
    if (!sprite_cs_bound_) {
        context_->CSSetShader(
            (sprite_filter_ == SpriteFilter::Xbrz ? xbrz_shader_ : linear_shader_).Get(), nullptr,
            0);
        context_->CSSetConstantBuffers(0, 1, sprite_constants_.GetAddressOf());
        sprite_cs_bound_ = true;
    }
    if (sprite_source_dirty_) {
        context_->CSSetShaderResources(0, 1, sprite_source_view_.GetAddressOf());
        sprite_source_dirty_ = false;
    }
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

bool Renderer::probe_sprite_compute() {
    sprite_compute_probed_ = true;
    sprite_compute_available_ = false;
    const auto fail = [&](const char* reason) {
        std::printf(
            "window: Direct3D 11 compute sprite filters disabled (%s); "
            "using pixel-shader fallback\n",
            reason);
        error_.clear();
        return false;
    };
    if (const auto* env = std::getenv("DREAM_DX11_NO_COMPUTE_FILTERS");
        env && env[0] && env[0] != '0')
        return fail("DREAM_DX11_NO_COMPUTE_FILTERS");
    if (!ensure_sprite_pipeline(SpriteFilter::LinearSoftening))
        return fail(error_.empty() ? "compute shader creation failed" : error_.c_str());

    // Run two consecutive dispatches of different sizes (8x4 then 4x4) to exercise
    // source Texture2D growth, CS t0 unbind/partial UpdateSubresource, UAV write,
    // RGBA channel packing, and readback consistency without touching the cache.
    constexpr unsigned kWide = 8, kSmall = 4, kHeight = 4, kScale = 2;
    auto source_desc = texture_desc(kWide, kHeight);
    source_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> src_tex;
    ComPtr<ID3D11ShaderResourceView> src_srv;
    if (FAILED(device_->CreateTexture2D(&source_desc, nullptr, &src_tex)) ||
        FAILED(device_->CreateShaderResourceView(src_tex.Get(), nullptr, &src_srv)))
        return fail("probe source allocation failed");

    auto dst_desc = texture_desc(kSmall * kScale, kHeight * kScale);
    dst_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Texture2D> dst_tex;
    ComPtr<ID3D11UnorderedAccessView> dst_uav;
    auto staging_desc = texture_desc(kSmall * kScale, kHeight * kScale);
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device_->CreateTexture2D(&dst_desc, nullptr, &dst_tex)) ||
        FAILED(device_->CreateUnorderedAccessView(dst_tex.Get(), nullptr, &dst_uav)) ||
        FAILED(device_->CreateTexture2D(&staging_desc, nullptr, &staging)))
        return fail("probe target allocation failed");

    std::array<std::uint32_t, kWide * kHeight> wide_pixels{};
    wide_pixels.fill(0xff0000ffu);
    std::array<std::uint32_t, kSmall * kHeight> small_pixels{};
    for (unsigned y = 0; y < kHeight; ++y) {
        for (unsigned x = 0; x < kSmall; ++x) {
            const std::uint32_t r = 30u + x * 60u;
            const std::uint32_t g = 20u + y * 65u;
            const std::uint32_t b = 220u - x * 45u;
            const std::uint32_t a = ((x + y) & 1u) ? 255u : 0u;
            small_pixels[y * kSmall + x] = r | (g << 8) | (b << 16) | (a << 24);
        }
    }

    ID3D11ShaderResourceView* empty_srv = nullptr;
    ID3D11UnorderedAccessView* empty_uav = nullptr;
    context_->CSSetShader(linear_shader_.Get(), nullptr, 0);
    context_->CSSetConstantBuffers(0, 1, sprite_constants_.GetAddressOf());

    context_->UpdateSubresource(src_tex.Get(), 0, nullptr, wide_pixels.data(), kWide * 4u, 0);
    const std::uint32_t wide_const[] = {kWide, kHeight, kScale, 0};
    if (!update_constants(sprite_constants_.Get(), wide_const, sizeof wide_const))
        return fail("probe constant update failed");
    context_->CSSetShaderResources(0, 1, src_srv.GetAddressOf());
    context_->CSSetUnorderedAccessViews(0, 1, dst_uav.GetAddressOf(), nullptr);
    context_->Dispatch(1, 1, 1);
    context_->CSSetUnorderedAccessViews(0, 1, &empty_uav, nullptr);
    context_->CSSetShaderResources(0, 1, &empty_srv);

    const D3D11_BOX small_box{0, 0, 0, kSmall, kHeight, 1};
    context_->UpdateSubresource(src_tex.Get(), 0, &small_box, small_pixels.data(), kSmall * 4u, 0);
    const std::uint32_t small_const[] = {kSmall, kHeight, kScale, 0};
    if (!update_constants(sprite_constants_.Get(), small_const, sizeof small_const))
        return fail("probe second constant update failed");
    context_->CSSetShaderResources(0, 1, src_srv.GetAddressOf());
    context_->CSSetUnorderedAccessViews(0, 1, dst_uav.GetAddressOf(), nullptr);
    context_->Dispatch(1, 1, 1);
    context_->CSSetUnorderedAccessViews(0, 1, &empty_uav, nullptr);
    context_->CSSetShaderResources(0, 1, &empty_srv);

    context_->CopyResource(staging.Get(), dst_tex.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return fail("probe readback failed");

    const auto fetch_premul = [&](int x, int y) {
        const auto cx = static_cast<unsigned>(std::clamp(x, 0, static_cast<int>(kSmall) - 1));
        const auto cy = static_cast<unsigned>(std::clamp(y, 0, static_cast<int>(kHeight) - 1));
        const auto px = small_pixels[cy * kSmall + cx];
        const float a = static_cast<float>(px >> 24) / 255.0f;
        return std::array<float, 4>{static_cast<float>(px & 255u) / 255.0f * a,
                                    static_cast<float>((px >> 8) & 255u) / 255.0f * a,
                                    static_cast<float>((px >> 16) & 255u) / 255.0f * a, a};
    };
    const auto lerp4 = [](std::array<float, 4> a, std::array<float, 4> b, float t) {
        return std::array<float, 4>{a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t,
                                    a[2] + (b[2] - a[2]) * t, a[3] + (b[3] - a[3]) * t};
    };

    bool match = true;
    for (unsigned y = 0; y < kHeight * kScale && match; ++y) {
        const auto* row =
            reinterpret_cast<const std::uint32_t*>(static_cast<const std::uint8_t*>(mapped.pData) +
                                                   static_cast<std::size_t>(y) * mapped.RowPitch);
        const float src_y = (static_cast<float>(y) + 0.5f) / static_cast<float>(kScale) - 0.5f;
        const int oy = static_cast<int>(std::floor(src_y));
        const float wy = std::clamp(src_y - std::floor(src_y), 0.0f, 1.0f);
        for (unsigned x = 0; x < kSmall * kScale && match; ++x) {
            const float src_x = (static_cast<float>(x) + 0.5f) / static_cast<float>(kScale) - 0.5f;
            const int ox = static_cast<int>(std::floor(src_x));
            const float wx = std::clamp(src_x - std::floor(src_x), 0.0f, 1.0f);
            const auto top = lerp4(fetch_premul(ox, oy), fetch_premul(ox + 1, oy), wx);
            const auto bot = lerp4(fetch_premul(ox, oy + 1), fetch_premul(ox + 1, oy + 1), wx);
            auto rgba = lerp4(top, bot, wy);
            if (rgba[3] > 0.0f) {
                rgba[0] /= rgba[3];
                rgba[1] /= rgba[3];
                rgba[2] /= rgba[3];
            } else {
                rgba = {};
            }
            const auto actual = row[x];
            for (unsigned c = 0; c < 4; ++c) {
                const int expected =
                    static_cast<int>(std::lround(std::clamp(rgba[c], 0.0f, 1.0f) * 255.0f));
                const int got = static_cast<int>((actual >> (c * 8u)) & 255u);
                if (std::abs(expected - got) > 2) {
                    match = false;
                    break;
                }
            }
        }
    }
    context_->Unmap(staging.Get(), 0);
    sprite_cs_bound_ = false;
    sprite_source_dirty_ = true;
    if (!match)
        return fail("probe output mismatch");
    sprite_compute_available_ = true;
    return true;
}

bool Renderer::prepare_filtered_sprites(const Frame& frame) {
    frame_sprites_.clear();
    sprite_fallbacks_.clear();
    if (!sprite_scale_)
        return true;
    if (sprite_filter_ != SpriteFilter::LinearJoin && !ensure_sprite_pipeline(sprite_filter_)) {
        sprite_compute_available_ = false;
        std::printf(
            "window: Direct3D 11 compute shader unavailable (%s); "
            "using pixel-shader fallback\n",
            error_.c_str());
        error_.clear();
        return false;
    }
    sprite_cs_bound_ = false;
    sprite_source_dirty_ = true;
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
    if (sprite_cs_bound_) {
        ID3D11ShaderResourceView* empty = nullptr;
        context_->CSSetShaderResources(0, 1, &empty);
    }
    if (sprite_filter_ != SpriteFilter::LinearJoin && !sprite_compute_available_) {
        frame_sprites_.clear();
        sprite_fallbacks_.clear();
        return false;
    }
    return true;
}

bool Renderer::render(Target& target, Frame& frame, float alpha_ref, const FogSettings& fog,
                      float integer_texture_step, const std::function<void()>& textures_ready) {
    using Clock = std::chrono::steady_clock;
    const bool timed = native_.timings;
    auto mark = timed ? Clock::now() : Clock::time_point{};
    const auto elapsed = [&](unsigned long long& total) {
        if (timed) {
            const auto now = Clock::now();
            total += static_cast<unsigned long long>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(now - mark).count());
            mark = now;
        }
    };
    // Filtering rewrites sprite UVs or walks each strip's UVs after the buffer is unmapped.
    const bool native_input = frame.has_native();
    if (native_input && (sprite_scale_ || integer_texture_step > 0.0f))
        frame.materialize_vertices();
    ID3D11ShaderResourceView* empty = nullptr;
    context_->PSSetShaderResources(0, 1, &empty);
    const bool linear_join = sprite_scale_ && sprite_filter_ == SpriteFilter::LinearJoin;
    if (sprite_scale_ && !linear_join && !sprite_compute_probed_)
        probe_sprite_compute();
    const bool use_filtered = sprite_scale_ && (linear_join || sprite_compute_available_) &&
                              prepare_filtered_sprites(frame);
    if (!use_filtered) {
        frame_sprites_.clear();
        sprite_fallbacks_.clear();
        const unsigned linear_level = sprite_scale_ && !linear_join && !sprite_compute_available_
                                          ? (sprite_scale_ >= 4u ? 4u : 2u)
                                          : 0u;
        linear_atlas_.prepare(frame, vram_, palette_, linear_level);
    } else {
        linear_atlas_.prepare(frame, vram_, palette_, 0u);
    }
    const bool premultiplied = !frame_sprites_.empty() && sprite_filter_ == SpriteFilter::Xbrz;
    const bool bilinear_sprites = premultiplied || linear_join;
    auto* sprite_sampler = (frame_sprites_.empty() && !linear_atlas_.size())
                               ? nullptr
                               : sampler(bilinear_sprites ? 1u << 13 : 0u, false);
    if (!sprite_sampler)
        frame_sprites_.clear();
    if (!prepare_textures(frame))
        return false;
    if (textures_ready)
        textures_ready();
    context_->ClearRenderTargetView(target.rtv.Get(), kBlack);
    context_->ClearDepthStencilView(target.depth.Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);
    const auto vertex_count = frame.vertex_count();
    if (!vertex_count)
        return true;
    elapsed(native_.texture_ns);
    const bool direct = frame.has_native();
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
    } else if (linear_atlas_.size()) {
        vertices = linear_atlas_.vertices(frame);
    }
    if (direct) {
        if (vertex_count > std::numeric_limits<UINT>::max() / sizeof(Vertex))
            return check(E_INVALIDARG, "native vertex stream size");
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (!map_stream(vertices_, D3D11_BIND_VERTEX_BUFFER, vertex_count * sizeof(Vertex), mapped))
            return false;
        // WRITE_DISCARD may return write-combined memory. Emit once in final index order,
        // including any CPU background, and use strip metadata for all later decisions.
        frame.write_vertices({static_cast<Vertex*>(mapped.pData), vertex_count});
        context_->Unmap(vertices_.buffer.Get(), 0);
    } else if (!upload(vertices_, D3D11_BIND_VERTEX_BUFFER, std::as_bytes(vertices))) {
        return false;
    }
    elapsed(native_.upload_ns);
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
    if (!update_constants(frame_constants_.Get(), &constants, sizeof constants))
        return false;
    if (!palette_texture_) {
        auto desc = texture_desc(1024, 1);
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data{palette_.data(), 1024u * 4u, 0};
        if (!check(device_->CreateTexture2D(&desc, &data, &palette_texture_), "palette texture") ||
            !check(
                device_->CreateShaderResourceView(palette_texture_.Get(), nullptr, &palette_view_),
                "palette SRV"))
            return false;
        palette_dirty_ = false;
    } else if (palette_dirty_) {
        context_->UpdateSubresource(palette_texture_.Get(), 0, nullptr, palette_.data(), 1024u * 4u,
                                    0);
        palette_dirty_ = false;
    }
    ID3D11Buffer* buffers[] = {frame_constants_.Get(), draw_constants_.Get()};
    context_->VSSetConstantBuffers(0, 2, buffers);
    context_->PSSetConstantBuffers(0, 2, buffers);

    elapsed(native_.setup_ns);
    items_.clear();
    items_.reserve(frame.polygon_count());
    for (const auto list : {ListType::Opaque, ListType::PunchThrough, ListType::Translucent}) {
        const auto first = items_.size();
        for (const auto& p : frame.lists[static_cast<unsigned>(list)]) {
            float depth = 0;
            if (list == ListType::Translucent) {
                if (direct)
                    depth = p.native_depth;
                else
                    for (const auto& v : std::span(frame.vertices).subspan(p.first, p.count))
                        depth = std::max(depth, v.z);
            }
            items_.push_back(
                {&p, depth, list == ListType::Translucent, list == ListType::PunchThrough});
        }
        if (list == ListType::Translucent)
            std::stable_sort(
                items_.begin() + static_cast<std::ptrdiff_t>(first), items_.end(),
                [](const DrawItem& a, const DrawItem& b) { return a.depth < b.depth; });
    }
    elapsed(native_.sort_ns);
    const bool hires = frame.sprite_hires && (target.width != 640 || target.height != 480);
    if (batch_mode_ != BatchMode::Off)
        prepare_batches(direct ? vertex_count : vertices.size(), integer_texture_step, hires);
    else
        batch_.clear();
    elapsed(native_.batch_ns);
    if (batch_stats_) {
        ++frames_;
        strips_ += items_.size();
    }
    if (hires) {
        if (!render_hires(target, vertices, alpha_ref, integer_texture_step, sprite_sampler,
                          premultiplied))
            return false;
    } else {
        bind_geometry(target);
        if (!draw_items(vertices, alpha_ref, integer_texture_step, sprite_sampler, premultiplied, 0,
                        items_.size()))
            return false;
    }
    elapsed(native_.submit_ns);
    if (timed)
        ++native_.frames;
    if (direct) {
        ++native_.direct;
        native_.vertices += vertex_count;
    } else if (native_input) {
        ++native_.fallback;
    }
    return true;
}

void Renderer::bind_geometry(Target& target) {
    context_->OMSetRenderTargets(1, target.rtv.GetAddressOf(), target.depth.Get());
    const D3D11_VIEWPORT viewport{
        0, 0, static_cast<float>(target.width), static_cast<float>(target.height), 0, 1};
    context_->RSSetViewports(1, &viewport);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    constexpr UINT stride = sizeof(Vertex), offset = 0;
    context_->IASetVertexBuffers(0, 1, vertices_.buffer.GetAddressOf(), &stride, &offset);
    context_->PSSetShaderResources(1, 1, palette_view_.GetAddressOf());
    if (!batch_.runs.empty())
        context_->IASetIndexBuffer(indices_.buffer.Get(), DXGI_FORMAT_R32_UINT, 0);
    if (!batch_.origins.empty()) {
        constexpr UINT origin_stride = sizeof(TileOrigin);
        context_->IASetVertexBuffers(1, 1, origins_.buffer.GetAddressOf(), &origin_stride, &offset);
        context_->IASetInputLayout(atlas_layout_.Get());
        context_->VSSetShader(atlas_vs_.Get(), nullptr, 0);
        context_->PSSetShader(atlas_ps_.Get(), nullptr, 0);
    } else {
        context_->IASetInputLayout(input_layout_.Get());
        context_->VSSetShader(geometry_vs_.Get(), nullptr, 0);
        context_->PSSetShader(geometry_ps_.Get(), nullptr, 0);
    }
}

bool Renderer::draw_items(std::span<const Vertex> vertices, float alpha_ref,
                          float integer_texture_step, ID3D11SamplerState* sprite_sampler,
                          bool premultiplied, std::size_t begin, std::size_t end) {
    ID3D11DepthStencilState* bound_depth = nullptr;
    ID3D11RasterizerState* bound_raster = nullptr;
    ID3D11BlendState* bound_blend = nullptr;
    ID3D11ShaderResourceView* bound_texture = nullptr;
    ID3D11SamplerState* bound_sampler = nullptr;
    DrawConstants last_draw{};
    bool first_draw = true;
    auto next = batch_.runs.begin();
    if (begin)
        next = std::lower_bound(next, batch_.runs.end(), begin,
                                [](const StripRun& r, std::size_t n) { return r.begin < n; });
    for (std::size_t i = begin; i < end;) {
        const auto& item = items_[i];
        const auto* run = next != batch_.runs.end() && next->begin == i ? &*next++ : nullptr;
        i = run ? run->end : i + 1;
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
        } else if (const auto* linear = sprite_sampler ? linear_atlas_.find(p.first) : nullptr) {
            binding.view = linear_pages_[linear->page].view.Get();
            binding.tile = linear->tile;
            draw_sampler = sprite_sampler;
        } else if (p.pcw & 8u) {
            if (const auto it = bindings_.find(SpriteAtlas::key(p)); it != bindings_.end()) {
                binding = it->second;
                const auto sampler_tsp = binding.gpu_palette ? (p.tsp & ~(3u << 13)) : p.tsp;
                draw_sampler = sampler(sampler_tsp, binding.tiled);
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
        if (run && run->per_vertex_tile)
            draw.sprite_tile[0] = draw.sprite_tile[1] = 0.0f;
        if (binding.gpu_palette) {
            const auto fmt = static_cast<PixelFormat>((p.tcw >> 27) & 7u);
            draw.mode |= (tsp_filter_mode(p.tsp) ? 2u : 1u) << 13;
            draw.palette_base = palette_base_from_tcw(p.tcw, fmt);
        }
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
            if (!update_constants(draw_constants_.Get(), &draw, sizeof draw))
                return false;
            last_draw = draw;
        }
        first_draw = false;
        if (run)
            context_->DrawIndexed(run->count, run->start, 0);
        else
            context_->Draw(p.count, p.first);
        if (batch_stats_) {
            ++draws_;
            if (run && run->per_vertex_tile)
                ++atlas_runs_;
        }
    }
    return true;
}

bool Renderer::composite(Target& target, CompositePass pass) {
    const bool depth = pass == CompositePass::Depth;
    const bool overlay = pass == CompositePass::Overlay;
    if (depth) {
        context_->OMSetRenderTargets(0, nullptr, target.depth.Get());
    } else {
        context_->OMSetRenderTargets(1, target.rtv.GetAddressOf(), nullptr);
    }
    const D3D11_VIEWPORT viewport{
        0, 0, static_cast<float>(target.width), static_cast<float>(target.height), 0, 1};
    context_->RSSetViewports(1, &viewport);
    context_->RSSetState(raster_states_[0].Get());
    context_->OMSetDepthStencilState(depth ? depth_states_[7u | 8u].Get() : nullptr, 0);
    context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context_->VSSetShader(composite_vs_.Get(), nullptr, 0);
    context_->PSSetShader(depth     ? copy_depth_ps_.Get()
                          : overlay ? restore_ps_.Get()
                                    : present_ps_.Get(),
                          nullptr, 0);
    if (!depth) {
        auto* linear = sampler(1u << 13, false);
        if (!linear)
            return false;
        context_->PSSetSamplers(0, 1, &linear);
        if (!overlay) {
            // A single tap makes the ordinary presentation shader a linear blit.
            DrawConstants draw{};
            draw.mode = draw.clip_mode = 1;
            if (!update_constants(draw_constants_.Get(), &draw, sizeof draw))
                return false;
        }
    }
    ID3D11ShaderResourceView* views[] = {depth     ? base_depth_.Get()
                                         : overlay ? before_layer_.view.Get()
                                                   : base_layer_.view.Get(),
                                         overlay ? base_layer_.view.Get() : nullptr};
    context_->PSSetShaderResources(0, 2, views);
    context_->Draw(3, 0);
    ID3D11ShaderResourceView* empty[2]{};
    context_->PSSetShaderResources(0, 2, empty);
    return true;
}

bool Renderer::render_hires(Target& target, std::span<const Vertex> vertices, float alpha_ref,
                            float integer_texture_step, ID3D11SamplerState* sprite_sampler,
                            bool premultiplied) {
    if (!composite_vs_ &&
        !check(device_->CreateVertexShader(dx11_composite_vertex, sizeof dx11_composite_vertex,
                                           nullptr, &composite_vs_),
               "composite vertex shader"))
        return false;
    if (!restore_ps_ &&
        !check(device_->CreatePixelShader(dx11_restore_pixel, sizeof dx11_restore_pixel, nullptr,
                                          &restore_ps_),
               "restore pixel shader"))
        return false;
    if (!copy_depth_ps_ &&
        !check(device_->CreatePixelShader(dx11_copy_depth, sizeof dx11_copy_depth, nullptr,
                                          &copy_depth_ps_),
               "copy depth shader"))
        return false;
    if (!resize_target(base_layer_, 640, 480))
        return false;
    context_->ClearRenderTargetView(base_layer_.rtv.Get(), kBlack);
    context_->ClearDepthStencilView(base_layer_.depth.Get(), D3D11_CLEAR_DEPTH, 0.0f, 0);

    // Keep a complete guest-resolution reference, including the sprites. Draw
    // each marked range again at viewport resolution, with the reference depth.
    // Later ordinary draws can obscure those sprites in the original sorted order.
    bool seen_sprite = false;
    for (std::size_t begin = 0; begin < items_.size();) {
        const bool sprites = items_[begin].polygon->sprite_group != 0;
        auto end = begin + 1;
        while (end < items_.size() && (items_[end].polygon->sprite_group != 0) == sprites) ++end;
        const auto draw = [&](Target& dst) {
            bind_geometry(dst);
            return draw_items(vertices, alpha_ref, integer_texture_step, sprite_sampler,
                              premultiplied, begin, end);
        };
        if (sprites && !seen_sprite && !composite(target, CompositePass::Background))
            return false;
        if (!sprites && seen_sprite) {
            if (!before_layer_.view) {
                auto desc = texture_desc(base_layer_.width, base_layer_.height);
                desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                if (!check(device_->CreateTexture2D(&desc, nullptr, &before_layer_.image),
                           "overlay snapshot") ||
                    !check(device_->CreateShaderResourceView(before_layer_.image.Get(), nullptr,
                                                             &before_layer_.view),
                           "overlay snapshot SRV"))
                    return false;
            }
            context_->CopyResource(before_layer_.image.Get(), base_layer_.colour.Get());
        }
        // Both draws must start from the depth at the beginning of this range.
        // Copying it afterwards makes a depth-writing sprite fail its own strict test.
        if (sprites && !composite(target, CompositePass::Depth))
            return false;
        if (!draw(base_layer_))
            return false;
        if (sprites) {
            if (!draw(target))
                return false;
            seen_sprite = true;
        } else if (seen_sprite && !composite(target, CompositePass::Overlay)) {
            return false;
        }
        begin = end;
    }
    return seen_sprite || composite(target, CompositePass::Background);
}

bool Renderer::begin_present(std::uint32_t width, std::uint32_t height) {
    if (!width || !height)
        return false;
    if (width_ != width || height_ != height || !back_rtv_) {
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        back_rtv_.Reset();
        back_buffer_.Reset();
        if (!check(swapchain_->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN,
                                             allow_tearing_ ? kAllowTearing : 0u),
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
    const auto crop = presentation.crop;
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
    update_constants(frame_constants_.Get(), &frame, sizeof frame);
    const float taps_x = static_cast<float>(width) / static_cast<float>(rect.width);
    const float taps_y =
        static_cast<float>(height) * crop.uv_span() / static_cast<float>(rect.height);
    const DrawConstants draw{
        {0, crop.top_uv(), 1, 1.0f - crop.bottom_uv()},
        static_cast<unsigned>(std::clamp(std::ceil(taps_x - 0.05f), 1.0f, 4.0f)),
        static_cast<unsigned>(std::clamp(std::ceil(taps_y - 0.05f), 1.0f, 4.0f)),
        0,
        0,
        {},
        {},
        {},
        0,
        {}};
    update_constants(draw_constants_.Get(), &draw, sizeof draw);
    ID3D11Buffer* buffers[] = {frame_constants_.Get(), draw_constants_.Get()};
    context_->VSSetConstantBuffers(0, 2, buffers);
    context_->PSSetConstantBuffers(0, 2, buffers);
    const auto effective_height = crop.visible_height(height);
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
