#include "dream/render/dx9/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <utility>

#include "dream/render/presentation.h"
#include "dream/render/tsp.h"

#include "../d3d_runtime.h"
#include "dx9_geometry_pixel.h"
#include "dx9_geometry_vertex.h"
#include "dx9_present_pixel.h"
#include "dx9_present_vertex.h"
#include <SDL3/SDL.h>

namespace dream::render::dx9 {
namespace {

constexpr D3DFORMAT kColourFormat = D3DFMT_A8R8G8B8;
constexpr DWORD kBlack = 0xff000000u;
constexpr std::size_t kMaxTextures = 8192;
constexpr std::size_t kEvictThreshold = kMaxTextures * 3 / 4;
constexpr std::uint64_t kEvictGraceFrames = 120;
constexpr std::size_t kMaxRoutineEvictions = 8;

constexpr std::uint32_t swap_red_blue(std::uint32_t pixel) {
    return (pixel & 0xff00ff00u) | (pixel & 0xffu) << 16 | (pixel & 0xff0000u) >> 16;
}

void unpack_rgba(std::uint32_t rgba, float* out) {
    for (unsigned i = 0; i < 4; ++i) out[i] = static_cast<float>((rgba >> (i * 8)) & 255u) / 255.0f;
}

D3DTEXTUREADDRESS address_mode(bool clamp, bool flip, bool tiled) {
    if (clamp || !tiled)
        return D3DTADDRESS_CLAMP;
    return flip ? D3DTADDRESS_MIRROR : D3DTADDRESS_WRAP;
}

struct DrawItem {
    const Polygon* polygon;
    float depth;
    bool translucent, punch_through;
};

template <std::size_t Size>
auto shader_words(const BYTE (&bytes)[Size]) {
    static_assert(Size % sizeof(DWORD) == 0);
    std::array<DWORD, Size / sizeof(DWORD)> words;
    std::memcpy(words.data(), bytes, Size);
    return words;
}

}  // namespace

bool Renderer::check(HRESULT result, const char* operation) {
    if (SUCCEEDED(result))
        return true;
#ifdef DREAM_WITH_DX9_CLASSIC
    if (!device_ex_ && (result == D3DERR_DEVICELOST || result == D3DERR_DEVICENOTRESET))
        device_lost_ = true;
#endif
    char code[16]{};
    std::snprintf(code, sizeof code, "0x%08lx", static_cast<unsigned long>(result));
    error_ = std::string(operation) + " failed (" + code + ')';
    return false;
}

bool Renderer::create(SDL_Window* window, bool vsync, bool validation, bool classic) {
    (void)validation;  // D3D9 uses the installed runtime's validation configuration.
    static const D3dRuntime runtime(L"d3d9.dll");
    const auto hwnd = static_cast<HWND>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (!hwnd) {
        error_ = "SDL window has no Win32 handle";
        return false;
    }
    ComPtr<IDirect3D9> d3d;
    ComPtr<IDirect3D9Ex> d3d_ex;
    if (classic) {
#ifdef DREAM_WITH_DX9_CLASSIC
        const auto create = runtime.find<decltype(&Direct3DCreate9)>("Direct3DCreate9");
        if (create)
            d3d.Attach(create(D3D_SDK_VERSION));
        if (!d3d) {
            error_ = "Direct3DCreate9 failed";
            return false;
        }
#else
        error_ = "Classic Direct3D 9 was not built";
        return false;
#endif
    } else {
        const auto create_ex = runtime.find<decltype(&Direct3DCreate9Ex)>("Direct3DCreate9Ex");
        if (!create_ex) {
            error_ = "Direct3D 9Ex runtime unavailable";
            return false;
        }
        if (!check(create_ex(D3D_SDK_VERSION, &d3d_ex), "Direct3DCreate9Ex"))
            return false;
        d3d = d3d_ex;
    }

    D3DCAPS9 caps{};
    D3DDISPLAYMODE mode{};
    if (!check(d3d->GetDeviceCaps(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, &caps), "GetDeviceCaps") ||
        !check(d3d->GetAdapterDisplayMode(D3DADAPTER_DEFAULT, &mode), "GetAdapterDisplayMode"))
        return false;
    if (caps.VertexShaderVersion < D3DVS_VERSION(3, 0) ||
        caps.PixelShaderVersion < D3DPS_VERSION(3, 0) || !(caps.Caps2 & D3DCAPS2_DYNAMICTEXTURES)) {
        error_ = "Direct3D 9 needs Shader Model 3.0 and dynamic textures";
        return false;
    }
    const auto depth_supported = [&](D3DFORMAT format) {
        return SUCCEEDED(d3d->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, mode.Format,
                                                D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_SURFACE, format)) &&
               SUCCEEDED(d3d->CheckDepthStencilMatch(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL,
                                                     mode.Format, kColourFormat, format));
    };
    if (depth_supported(D3DFMT_D32F_LOCKABLE))
        depth_format_ = D3DFMT_D32F_LOCKABLE;
    else if (!depth_supported(depth_format_)) {
        error_ = "Direct3D 9 has no compatible depth format";
        return false;
    }
    if (SUCCEEDED(d3d->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, mode.Format,
                                         D3DUSAGE_DYNAMIC, D3DRTYPE_TEXTURE, D3DFMT_A8B8G8R8)))
        texture_format_ = D3DFMT_A8B8G8R8;
    supports_l8_ = SUCCEEDED(d3d->CheckDeviceFormat(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, mode.Format,
                                                    D3DUSAGE_DYNAMIC, D3DRTYPE_TEXTURE, D3DFMT_L8));

    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window, &w, &h);
    width_ = static_cast<std::uint32_t>(std::max(w, 1));
    height_ = static_cast<std::uint32_t>(std::max(h, 1));
    presentation_.Windowed = TRUE;
    presentation_.hDeviceWindow = hwnd;
    presentation_.BackBufferWidth = width_;
    presentation_.BackBufferHeight = height_;
    presentation_.BackBufferFormat = D3DFMT_X8R8G8B8;
    presentation_.BackBufferCount = classic ? 1 : 2;
    presentation_.SwapEffect = classic ? D3DSWAPEFFECT_DISCARD : D3DSWAPEFFECT_FLIPEX;
    presentation_.PresentationInterval =
        vsync ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
    constexpr DWORD flags = D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE;
    auto initial = presentation_;
    if (d3d_ex) {
        if (!check(d3d_ex->CreateDeviceEx(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, flags, &initial,
                                          nullptr, &device_ex_),
                   "CreateDeviceEx"))
            return false;
        device_ = device_ex_;
    }
#ifdef DREAM_WITH_DX9_CLASSIC
    else if (!check(d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, flags, &initial,
                                      &device_),
                    "CreateDevice"))
        return false;
#endif
    D3DADAPTER_IDENTIFIER9 adapter{};
    if (SUCCEEDED(d3d->GetAdapterIdentifier(D3DADAPTER_DEFAULT, 0, &adapter)))
        std::printf("window: Direct3D 9%s on %s (%s depth)\n", classic ? "" : "Ex",
                    adapter.Description,
                    depth_format_ == D3DFMT_D32F_LOCKABLE ? "32-bit float" : "24-bit");
    return create_shaders();
}

bool Renderer::create_shaders() {
    const auto geometry_vertex = shader_words(dx9_geometry_vertex);
    const auto geometry_pixel = shader_words(dx9_geometry_pixel);
    const auto present_vertex = shader_words(dx9_present_vertex);
    const auto present_pixel = shader_words(dx9_present_pixel);
    if (!check(device_->CreateVertexShader(geometry_vertex.data(), &geometry_vs_),
               "geometry vertex shader") ||
        !check(device_->CreatePixelShader(geometry_pixel.data(), &geometry_ps_),
               "geometry pixel shader") ||
        !check(device_->CreateVertexShader(present_vertex.data(), &present_vs_),
               "present vertex shader") ||
        !check(device_->CreatePixelShader(present_pixel.data(), &present_ps_),
               "present pixel shader"))
        return false;

    constexpr D3DVERTEXELEMENT9 layout[]{
        {0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0},
        {0, offsetof(Vertex, u), D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD,
         0},
        {0, offsetof(Vertex, base), D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR,
         0},
        {0, offsetof(Vertex, offset), D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT,
         D3DDECLUSAGE_COLOR, 1},
        D3DDECL_END()};
    constexpr D3DVERTEXELEMENT9 present_layout[]{
        {0, 0, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0}, D3DDECL_END()};
    return check(device_->CreateVertexDeclaration(layout, &geometry_layout_), "geometry layout") &&
           check(device_->CreateVertexDeclaration(present_layout, &present_layout_),
                 "present layout");
}

bool Renderer::resize_target(Target& target, std::uint32_t width, std::uint32_t height) {
    if (target.width == width && target.height == height)
        return true;
    Target next;
    const BOOL discard_depth = depth_format_ == D3DFMT_D24S8 ? TRUE : FALSE;
    if (!check(device_->CreateTexture(width, height, 1, D3DUSAGE_RENDERTARGET, kColourFormat,
                                      D3DPOOL_DEFAULT, &next.colour, nullptr),
               "offscreen texture") ||
        !check(next.colour->GetSurfaceLevel(0, &next.surface), "offscreen surface") ||
        !check(device_->CreateDepthStencilSurface(width, height, depth_format_, D3DMULTISAMPLE_NONE,
                                                  0, discard_depth, &next.depth, nullptr),
               "offscreen depth"))
        return false;
    next.width = width;
    next.height = height;
    target = std::move(next);
    return true;
}

bool Renderer::upload_texture(IDirect3DTexture9* texture, std::uint32_t width, std::uint32_t height,
                              const std::uint32_t* pixels) {
    D3DLOCKED_RECT locked{};
    if (!check(texture->LockRect(0, &locked, nullptr, D3DLOCK_DISCARD), "lock texture"))
        return false;
    auto* dest = static_cast<std::uint8_t*>(locked.pBits);
    const auto row_bytes = static_cast<std::size_t>(width) * sizeof(std::uint32_t);
    for (std::uint32_t y = 0; y < height; ++y) {
        if (texture_format_ == D3DFMT_A8B8G8R8) {
            std::memcpy(dest, pixels, row_bytes);
        } else {
            std::transform(pixels, pixels + width, reinterpret_cast<std::uint32_t*>(dest),
                           swap_red_blue);
        }
        dest += locked.Pitch;
        pixels += width;
    }
    return check(texture->UnlockRect(0), "unlock texture");
}

bool Renderer::upload_indices(IDirect3DTexture9* texture, std::uint32_t width, std::uint32_t height,
                              const std::uint8_t* indices) {
    D3DLOCKED_RECT locked{};
    if (!check(texture->LockRect(0, &locked, nullptr, D3DLOCK_DISCARD), "lock index texture"))
        return false;
    auto* dest = static_cast<std::uint8_t*>(locked.pBits);
    for (std::uint32_t y = 0; y < height; ++y) {
        std::memcpy(dest, indices, width);
        dest += locked.Pitch;
        indices += width;
    }
    return check(texture->UnlockRect(0), "unlock index texture");
}

bool Renderer::update_palette_texture() {
    if (palette_texture_ && !palette_dirty_)
        return true;
    if (!palette_texture_ &&
        !check(device_->CreateTexture(1024, 1, 1, D3DUSAGE_DYNAMIC, texture_format_,
                                      D3DPOOL_DEFAULT, &palette_texture_, nullptr),
               "palette texture"))
        return false;
    if (!upload_texture(palette_texture_.Get(), 1024, 1, palette_.data()))
        return false;
    palette_dirty_ = false;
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
        if (!info.indexed())
            continue;
        const auto count = info.format == PixelFormat::Palette4 ? 16u : 256u;
        const auto* old = palette_.data() + info.palette_base;
        if (!std::equal(old, old + count, next.data() + info.palette_base))
            entry.dirty = true;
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

void Renderer::set_sampler(DWORD slot, std::uint32_t tsp, bool tiled) {
    const DWORD filter = tsp_filter_mode(tsp) ? D3DTEXF_LINEAR : D3DTEXF_POINT;
    device_->SetSamplerState(slot, D3DSAMP_MINFILTER, filter);
    device_->SetSamplerState(slot, D3DSAMP_MAGFILTER, filter);
    device_->SetSamplerState(slot, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    device_->SetSamplerState(slot, D3DSAMP_ADDRESSU,
                             address_mode(tsp_clamp_u(tsp) != 0, tsp_flip_u(tsp) != 0, tiled));
    device_->SetSamplerState(slot, D3DSAMP_ADDRESSV,
                             address_mode(tsp_clamp_v(tsp) != 0, tsp_flip_v(tsp) != 0, tiled));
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
    const bool gpu_pal = supports_l8_ && source.valid &&
                         is_gpu_palette_eligible(source.info, source.needs_transform);
    const auto key = gpu_pal ? gpu_palette_cache_key(source.tcw, source.tsp, source.info.stride)
                             : source.cache_key();
    auto it = textures_.find(key);
    if (it == textures_.end()) {
        if (textures_.size() >= kMaxTextures)
            evict_textures(256, true);
        it = textures_.emplace(key, Texture{}).first;
        it->second.info = source.info;
        it->second.gpu_palette = gpu_pal;
        if (!source.valid) {
            it->second.dirty = false;
            ++failed;
        }
    }
    auto& entry = it->second;
    entry.last_used_frame = frame_index_;
    if (entry.dirty) {
        const auto& info = entry.info;
        const auto hash = entry.gpu_palette ? texture_index_hash(info, vram_.data(), vram_.size())
                                            : texture_content_hash(info, vram_.data(), vram_.size(),
                                                                   palette_.data());
        if (!entry.image || hash != entry.hash) {
            const bool decoded_ok =
                entry.gpu_palette
                    ? decode_palette_indices(info, vram_.data(), vram_.size(), decoded_indices_)
                    : decode_texture(info, vram_.data(), vram_.size(), palette_.data(),
                                     decoded_pixels_);
            if (!decoded_ok) {
                entry.dirty = false;
                ++failed;
                return {};
            }
            if (source.needs_transform)
                transform_.apply(info, hash, decoded_pixels_);
            const D3DFORMAT fmt = entry.gpu_palette ? D3DFMT_L8 : texture_format_;
            if (!entry.image &&
                !check(device_->CreateTexture(info.width, info.height, 1, D3DUSAGE_DYNAMIC, fmt,
                                              D3DPOOL_DEFAULT, &entry.image, nullptr),
                       "guest texture")) {
                ++failed;
                return {};
            }
            const bool uploaded_ok = entry.gpu_palette
                                         ? upload_indices(entry.image.Get(), info.width,
                                                          info.height, decoded_indices_.data())
                                         : upload_texture(entry.image.Get(), info.width,
                                                          info.height, decoded_pixels_.data());
            if (!uploaded_ok) {
                ++failed;
                return {};
            }
            entry.hash = hash;
            ++decoded;
        }
        entry.dirty = false;
    }
    return {entry.image.Get(),
            source.tiled,
            entry.gpu_palette,
            entry.hash,
            key,
            1.0f / static_cast<float>(entry.info.width),
            1.0f / static_cast<float>(entry.info.height)};
}

bool Renderer::prepare_textures(const Frame& frame) {
    ++frame_index_;
    bindings_.clear();
    if (textures_.size() > kEvictThreshold || ((frame_index_ & 15u) == 0 && !textures_.empty()))
        evict_textures(kMaxRoutineEvictions, false);
    for (std::size_t i = 0; i < joined_atlas_.image_count(); ++i) {
        const auto& source = joined_atlas_.image(i);
        if (i == joined_images_.size())
            joined_images_.emplace_back();
        auto& dest = joined_images_[i];
        if (!dest.image || dest.width != source.width || dest.height != source.height) {
            dest.image.Reset();
            if (!check(
                    device_->CreateTexture(source.width, source.height, 1, D3DUSAGE_DYNAMIC,
                                           texture_format_, D3DPOOL_DEFAULT, &dest.image, nullptr),
                    "joined sprite")) {
                ++failed;
                joined_atlas_.drop_image(i);
                continue;
            }
            dest.width = source.width;
            dest.height = source.height;
        }
        if (!upload_texture(dest.image.Get(), source.width, source.height, source.pixels.data())) {
            ++failed;
            joined_atlas_.drop_image(i);
        }
    }
    if (joined_atlas_.size() || linear_atlas_.size()) {
        atlas_.prepare(frame, vram_, palette_, transform_, [&](const Polygon& p) {
            return joined_atlas_.find(p.first) != nullptr || linear_atlas_.find(p.first) != nullptr;
        });
    } else {
        atlas_.prepare(frame, vram_, palette_, transform_);
    }
    constexpr auto side = SpriteAtlas::kSide;
    static_assert(side == LinearSpriteAtlas::kSide && side == 256);  // pvr_dx9.hlsl
    // Both paths can reuse the same dynamic textures as the page counts change.
    const auto total_pages = atlas_.page_count() + linear_atlas_.page_count();
    for (std::size_t i = 0; i < total_pages; ++i) {
        if (i == sprite_atlases_.size()) {
            ComPtr<IDirect3DTexture9> image;
            if (!check(device_->CreateTexture(side, side, 1, D3DUSAGE_DYNAMIC, texture_format_,
                                              D3DPOOL_DEFAULT, &image, nullptr),
                       "sprite atlas"))
                return false;
            sprite_atlases_.push_back(std::move(image));
        }
        const auto pixels =
            i < atlas_.page_count() ? atlas_.page(i) : linear_atlas_.page(i - atlas_.page_count());
        if (!upload_texture(sprite_atlases_[i].Get(), side, side, pixels.data()))
            return false;
    }
    for (const auto& [key, entry] : atlas_.entries()) {
        if (!entry.packed()) {
            bindings_[key] = texture(entry);
            continue;
        }
        bindings_[key] = {
            sprite_atlases_[entry.page].Get(), false, false, entry.hash, 0, 0.0f, 0.0f, entry.tile};
        ++decoded;
    }
    return true;
}

std::uint64_t Renderer::texture_hash(const Polygon& polygon) const {
    const auto it = bindings_.find(SpriteAtlas::key(polygon));
    if (it == bindings_.end() || !it->second.image)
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

bool Renderer::update_vertices(std::span<const Vertex> vertices) {
    if (vertices.size_bytes() > vertex_capacity_) {
        const auto bytes = static_cast<UINT>(std::max(vertices.size_bytes(), vertex_capacity_ * 2));
        ComPtr<IDirect3DVertexBuffer9> next;
        if (!check(device_->CreateVertexBuffer(bytes, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0,
                                               D3DPOOL_DEFAULT, &next, nullptr),
                   "vertex buffer"))
            return false;
        vertices_ = std::move(next);
        vertex_capacity_ = bytes;
    }
    void* dest = nullptr;
    if (!check(vertices_->Lock(0, static_cast<UINT>(vertices.size_bytes()), &dest, D3DLOCK_DISCARD),
               "lock vertex buffer"))
        return false;
    std::memcpy(dest, vertices.data(), vertices.size_bytes());
    return check(vertices_->Unlock(), "unlock vertex buffer");
}

bool Renderer::update_fog_table(const FogSettings& fog) {
    std::array<std::uint32_t, 128> texels{};
    for (std::size_t i = 0; i < texels.size(); ++i)
        texels[i] = static_cast<std::uint32_t>(fog.factor[i]) |
                    (static_cast<std::uint32_t>(fog.delta[i]) << 8) | kBlack;

    if (fog_texture_ && fog_texels_ == texels)
        return true;
    if (!fog_texture_ && !check(device_->CreateTexture(128, 1, 1, D3DUSAGE_DYNAMIC, texture_format_,
                                                       D3DPOOL_DEFAULT, &fog_texture_, nullptr),
                                "fog table texture"))
        return false;
    if (!upload_texture(fog_texture_.Get(), 128, 1, texels.data()))
        return false;
    fog_texels_ = texels;
    return true;
}

bool Renderer::render(Target& target, Frame& frame, float alpha_ref, const FogSettings& fog,
                      const std::function<void()>& textures_ready) {
    device_->SetTexture(0, nullptr);
    device_->SetTexture(1, nullptr);
    device_->SetTexture(2, nullptr);
    const bool linear_join = linear_level && frame.sprite_linear_join;
    joined_atlas_.prepare(frame, vram_, palette_, linear_join);
    linear_atlas_.prepare(frame, vram_, palette_, linear_join ? 0u : linear_level);
    if (!prepare_textures(frame))
        return false;
    if (textures_ready)
        textures_ready();
    if (!check(device_->SetDepthStencilSurface(nullptr), "clear depth binding") ||
        !check(device_->SetRenderTarget(0, target.surface.Get()), "bind offscreen target") ||
        !check(device_->SetDepthStencilSurface(target.depth.Get()), "bind offscreen depth") ||
        !check(device_->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, kBlack, 0.0f, 0),
               "clear offscreen target"))
        return false;
    if (frame.vertices.empty())
        return true;
    const auto vertices =
        joined_atlas_.size() ? joined_atlas_.vertices(frame) : linear_atlas_.vertices(frame);
    if (!update_vertices(vertices) || !update_fog_table(fog) || !update_palette_texture())
        return false;
    if (!check(device_->BeginScene(), "begin geometry scene"))
        return false;

    device_->SetVertexDeclaration(geometry_layout_.Get());
    device_->SetVertexShader(geometry_vs_.Get());
    device_->SetPixelShader(geometry_ps_.Get());
    device_->SetStreamSource(0, vertices_.Get(), 0, sizeof(Vertex));
    device_->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
    device_->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
    device_->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    device_->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    device_->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device_->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    device_->SetRenderState(D3DRS_FOGENABLE, FALSE);
    device_->SetRenderState(D3DRS_BLENDOP, D3DBLENDOP_ADD);
    device_->SetTexture(1, fog_texture_.Get());
    set_sampler(1, 0, false);
    device_->SetTexture(2, palette_texture_.Get());
    set_sampler(2, 0, false);

    // D3D9 rasterizes on integer pixel centres. Offset the geometry by half
    // a host pixel so point sampling agrees with the other backends.
    const float projection[]{2.0f / 640.0f, -2.0f / 480.0f,
                             -1.0f - 1.0f / static_cast<float>(target.width),
                             1.0f + 1.0f / static_cast<float>(target.height)};
    device_->SetVertexShaderConstantF(0, projection, 1);
    float fog_constant[4][4]{};
    unpack_rgba(fog.table_colour, fog_constant[0]);
    unpack_rgba(fog.vertex_colour, fog_constant[1]);
    unpack_rgba(fog.clamp_min, fog_constant[2]);
    unpack_rgba(fog.clamp_max, fog_constant[3]);
    std::swap(fog_constant[2][0], fog_constant[2][2]);
    std::swap(fog_constant[3][0], fog_constant[3][2]);
    device_->SetPixelShaderConstantF(6, fog_constant[0], 4);

    std::vector<DrawItem> items;
    items.reserve(frame.polygon_count());
    for (const auto list : {ListType::Opaque, ListType::PunchThrough, ListType::Translucent}) {
        const auto first = items.size();
        for (const auto& p : frame.lists[static_cast<unsigned>(list)]) {
            if (p.count < 3)
                continue;
            float depth = 0.0f;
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

    constexpr D3DBLEND src_factors[]{
        D3DBLEND_ZERO,     D3DBLEND_ONE,         D3DBLEND_DESTCOLOR, D3DBLEND_INVDESTCOLOR,
        D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA, D3DBLEND_DESTALPHA, D3DBLEND_INVDESTALPHA};
    constexpr D3DBLEND dst_factors[]{
        D3DBLEND_ZERO,     D3DBLEND_ONE,         D3DBLEND_SRCCOLOR,  D3DBLEND_INVSRCCOLOR,
        D3DBLEND_SRCALPHA, D3DBLEND_INVSRCALPHA, D3DBLEND_DESTALPHA, D3DBLEND_INVDESTALPHA};
    IDirect3DTexture9* image = nullptr;
    DWORD depth_mode = 8, cull_mode = 0, blend_factors = 64, sampler_mode = ~0u;
    bool depth_write = true, blended = false, first_draw = true;
    std::array<float, 20> last_constants{};
    std::array<float, 4> last_palette{};
    bool first_palette = true;
    for (const auto& item : items) {
        const auto& p = *item.polygon;
        const auto next_depth_mode = p.isp >> 29;
        if (next_depth_mode != depth_mode) {
            depth_mode = next_depth_mode;
            device_->SetRenderState(D3DRS_ZFUNC, D3DCMP_NEVER + depth_mode);
        }
        const bool next_depth_write = !item.translucent && (p.isp & (1u << 26)) == 0;
        if (next_depth_write != depth_write) {
            depth_write = next_depth_write;
            device_->SetRenderState(D3DRS_ZWRITEENABLE, depth_write);
        }
        const auto next_cull = (p.isp >> 27) & 3u;
        if (next_cull != cull_mode) {
            cull_mode = next_cull;
            device_->SetRenderState(
                D3DRS_CULLMODE,
                cull_mode < 2 ? D3DCULL_NONE : (cull_mode == 2 ? D3DCULL_CCW : D3DCULL_CW));
        }
        if (blended != item.translucent) {
            blended = item.translucent;
            device_->SetRenderState(D3DRS_ALPHABLENDENABLE, blended);
        }
        if (blended) {
            const auto src = tsp_src_instr(p.tsp);
            const auto dst = tsp_dst_instr(p.tsp);
            const auto next_factors = src * 8u + dst;
            if (next_factors != blend_factors) {
                blend_factors = next_factors;
                device_->SetRenderState(D3DRS_SRCBLEND, src_factors[src]);
                device_->SetRenderState(D3DRS_DESTBLEND, dst_factors[dst]);
            }
        }
        Binding binding{};
        const auto* joined = joined_atlas_.size() ? joined_atlas_.find(p.first) : nullptr;
        const auto* sprite = linear_atlas_.size() ? linear_atlas_.find(p.first) : nullptr;
        if (joined) {
            binding.image = joined_images_[joined->image].image.Get();
        } else if (sprite) {
            binding.image = sprite_atlases_[atlas_.page_count() + sprite->page].Get();
            binding.tile = sprite->tile;
        } else if (p.pcw & 8u) {
            if (const auto it = bindings_.find(SpriteAtlas::key(p)); it != bindings_.end())
                binding = it->second;
        }
        if (image != binding.image) {
            image = binding.image;
            device_->SetTexture(0, image);
        }
        if (image) {
            const auto sampler_tsp =
                joined ? JoinedSpriteAtlas::kSamplerTsp
                       : (sprite ? 0u : (binding.gpu_palette ? (p.tsp & ~(3u << 13)) : p.tsp));
            const auto next_sampler = tsp_sampler_key(sampler_tsp) | (binding.tiled ? 64u : 0u);
            if (sampler_mode != next_sampler) {
                sampler_mode = next_sampler;
                set_sampler(0, sampler_tsp, binding.tiled);
            }
        }

        const std::array constants{static_cast<float>(p.clip_x0),
                                   static_cast<float>(p.clip_y0),
                                   static_cast<float>(p.clip_x1),
                                   static_cast<float>(p.clip_y1),
                                   image ? 1.0f : 0.0f,
                                   static_cast<float>(tsp_shading_instruction(p.tsp)),
                                   tsp_ignore_texture_alpha(p.tsp) ? 1.0f : 0.0f,
                                   tsp_use_alpha(p.tsp) ? 1.0f : 0.0f,
                                   (p.pcw & 4u) ? 1.0f : 0.0f,
                                   tsp_colour_clamp(p.tsp) ? 1.0f : 0.0f,
                                   static_cast<float>(tsp_fog_control(p.tsp)),
                                   static_cast<float>(p.tile_clip),
                                   item.punch_through ? 1.0f : 0.0f,
                                   alpha_ref,
                                   fog.density,
                                   tsp_filter_mode(p.tsp) ? 1.0f : 0.0f,
                                   binding.tile[0],
                                   binding.tile[1],
                                   binding.tile[2],
                                   binding.tile[3]};
        if (first_draw || constants != last_constants) {
            device_->SetPixelShaderConstantF(1, constants.data(), 5);
            last_constants = constants;
            first_draw = false;
        }
        std::array<float, 4> pal_const{};
        if (binding.gpu_palette) {
            const auto fmt = static_cast<PixelFormat>((p.tcw >> 27) & 7u);
            pal_const = {tsp_filter_mode(p.tsp) ? 2.0f : 1.0f,
                         static_cast<float>(palette_base_from_tcw(p.tcw, fmt)), binding.inv_width,
                         binding.inv_height};
        }
        if (first_palette || pal_const != last_palette) {
            device_->SetPixelShaderConstantF(10, pal_const.data(), 1);
            last_palette = pal_const;
            first_palette = false;
        }
        if (!check(device_->DrawPrimitive(D3DPT_TRIANGLESTRIP, p.first, p.count - 2),
                   "draw polygon")) {
            device_->EndScene();
            return false;
        }
    }
    return check(device_->EndScene(), "end geometry scene");
}

#ifdef DREAM_WITH_DX9_CLASSIC
bool Renderer::prepare_frame(std::uint32_t width, std::uint32_t height,
                             const std::function<void()>& before_reset,
                             const std::function<bool()>& after_reset) {
    if (!device_lost_)
        return true;
    if (!width || !height)
        return false;
    const auto state = device_->TestCooperativeLevel();
    if (state == D3DERR_DEVICELOST)
        return false;
    // Only lost/not-reset failures are retryable. Report other failures to the host.
    device_lost_ = false;
    if (state != D3DERR_DEVICENOTRESET && !check(state, "TestCooperativeLevel"))
        return false;
    if (!reset_pending_) {
        // No further D3D calls except Reset, TestCooperativeLevel and Release
        // are legal after a failed Reset. Invalidate just once across retries.
        before_reset();
        resized_chain_.Reset();
        vertices_.Reset();
        vertex_capacity_ = 0;
        fog_texture_.Reset();
        palette_texture_.Reset();
        palette_dirty_ = true;
        uploaded_.Reset();
        uploaded_width_ = uploaded_height_ = 0;
        bindings_.clear();
        textures_.clear();
        sprite_atlases_.clear();
        joined_images_.clear();
        reset_pending_ = true;
    }

    // The runtime modifies its input. Preserve the implicit chain dimensions.
    presentation_.BackBufferWidth = width;
    presentation_.BackBufferHeight = height;
    auto next = presentation_;
    if (!check(device_->Reset(&next), "Reset"))
        return false;
    reset_pending_ = false;
    width_ = width;
    height_ = height;
    if (!after_reset()) {
        error_ = "Direct3D 9 overlay restore failed";
        return false;
    }
    error_.clear();
    return true;
}
#endif

HRESULT Renderer::get_back_buffer(IDirect3DSurface9** surface) const {
#ifdef DREAM_WITH_DX9_CLASSIC
    if (resized_chain_)
        return resized_chain_->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, surface);
#endif
    return device_->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, surface);
}

bool Renderer::begin_present(std::uint32_t width, std::uint32_t height) {
    if (!width || !height)
        return false;
    if (width != width_ || height != height_) {
        auto next = presentation_;
        next.BackBufferWidth = width;
        next.BackBufferHeight = height;
        if (device_ex_) {
            if (!check(device_ex_->ResetEx(&next, nullptr), "resize swap chain"))
                return false;
        }
#ifdef DREAM_WITH_DX9_CLASSIC
        else {
            // Reset would discard the paused frame and all default-pool resources.
            // Reuse the implicit chain whenever its original size fits again.
            ComPtr<IDirect3DSwapChain9> chain;
            if ((width != presentation_.BackBufferWidth ||
                 height != presentation_.BackBufferHeight) &&
                !check(device_->CreateAdditionalSwapChain(&next, &chain), "resize swap chain"))
                return false;
            resized_chain_ = std::move(chain);
        }
#endif
        width_ = width;
        height_ = height;
    }
    ComPtr<IDirect3DSurface9> back_buffer;
    if (!check(get_back_buffer(&back_buffer), "get backbuffer") ||
        !check(device_->SetDepthStencilSurface(nullptr), "unbind depth") ||
        !check(device_->SetRenderTarget(0, back_buffer.Get()), "bind backbuffer") ||
        !check(device_->Clear(0, nullptr, D3DCLEAR_TARGET, kBlack, 0.0f, 0), "clear backbuffer") ||
        !check(device_->BeginScene(), "begin presentation scene"))
        return false;
    return true;
}

void Renderer::present_image(const Target* target, const std::uint32_t* pixels, std::uint32_t width,
                             std::uint32_t height, PresentationOptions presentation) {
    if (!target && !pixels)
        return;
    IDirect3DTexture9* image = target ? target->colour.Get() : nullptr;
    if (!target) {
        device_->SetTexture(0, nullptr);
        if (width != uploaded_width_ || height != uploaded_height_) {
            ComPtr<IDirect3DTexture9> next;
            if (!check(device_->CreateTexture(width, height, 1, D3DUSAGE_DYNAMIC, texture_format_,
                                              D3DPOOL_DEFAULT, &next, nullptr),
                       "framebuffer texture"))
                return;
            uploaded_ = std::move(next);
            uploaded_width_ = width;
            uploaded_height_ = height;
        }
        if (!upload_texture(uploaded_.Get(), width, height, pixels))
            return;
        image = uploaded_.Get();
    }
    const auto rect = presentation.viewport(width_, height_);
    if (!rect.width || !rect.height)
        return;

    const D3DVIEWPORT9 viewport{rect.x, rect.y, rect.width, rect.height, 0.0f, 1.0f};
    device_->SetViewport(&viewport);
    device_->SetVertexDeclaration(present_layout_.Get());
    device_->SetVertexShader(present_vs_.Get());
    device_->SetPixelShader(present_ps_.Get());
    device_->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
    device_->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    device_->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device_->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    device_->SetTexture(0, image);
    set_sampler(0, 1u << 13, false);
    const float projection[]{2.0f, -2.0f, -1.0f - 1.0f / static_cast<float>(rect.width),
                             1.0f + 1.0f / static_cast<float>(rect.height)};
    device_->SetVertexShaderConstantF(0, projection, 1);
    const auto crop = presentation.crop;
    const float vertical_uv[]{crop.top_uv(), 1.0f - crop.bottom_uv(), 0.0f, 0.0f};
    device_->SetVertexShaderConstantF(1, vertical_uv, 1);
    const float w = static_cast<float>(width);
    const float h = static_cast<float>(height);
    const float ratio_x = w / static_cast<float>(rect.width);
    const float ratio_y = h * crop.uv_span() / static_cast<float>(rect.height);
    const float taps[]{1.0f / w, 1.0f / h, std::clamp(std::ceil(ratio_x - 0.05f), 1.0f, 4.0f),
                       std::clamp(std::ceil(ratio_y - 0.05f), 1.0f, 4.0f)};
    device_->SetPixelShaderConstantF(0, taps, 1);
    constexpr float triangle[][2]{{0, 0}, {2, 0}, {0, 2}};
    device_->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, triangle, sizeof triangle[0]);
}

bool Renderer::end_present(bool capture) {
    if (!check(device_->EndScene(), "end presentation scene"))
        return false;
    if (capture) {
        ComPtr<IDirect3DSurface9> back_buffer;
        if (check(get_back_buffer(&back_buffer), "read backbuffer") &&
            read_surface(back_buffer.Get(), presented_pixels_)) {
            presented_width_ = width_;
            presented_height_ = height_;
        }
    }
#ifdef DREAM_WITH_DX9_CLASSIC
    if (!device_ex_) {
        const auto status = resized_chain_
                                ? resized_chain_->Present(nullptr, nullptr, nullptr, nullptr, 0)
                                : device_->Present(nullptr, nullptr, nullptr, nullptr);
        return check(status, "Present");
    }
#endif
    return check(device_ex_->PresentEx(nullptr, nullptr, nullptr, nullptr, 0), "PresentEx");
}

bool Renderer::read_surface(IDirect3DSurface9* surface, std::vector<std::uint32_t>& pixels) {
    D3DSURFACE_DESC desc{}, cached{};
    if (!check(surface->GetDesc(&desc), "read surface description"))
        return false;
    if (read_buffer_)
        read_buffer_->GetDesc(&cached);
    if (cached.Width != desc.Width || cached.Height != desc.Height ||
        cached.Format != desc.Format) {
        read_buffer_.Reset();
        if (!check(device_->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format,
                                                        D3DPOOL_SYSTEMMEM, &read_buffer_, nullptr),
                   "readback surface"))
            return false;
    }
    if (!check(device_->GetRenderTargetData(surface, read_buffer_.Get()), "copy render target"))
        return false;
    D3DLOCKED_RECT locked{};
    if (!check(read_buffer_->LockRect(&locked, nullptr, D3DLOCK_READONLY), "lock readback"))
        return false;
    pixels.resize(static_cast<std::size_t>(desc.Width) * desc.Height);
    const auto* data = static_cast<const std::uint8_t*>(locked.pBits);
    auto* out = pixels.data();
    for (UINT y = 0; y < desc.Height; ++y) {
        const auto* row = reinterpret_cast<const std::uint32_t*>(data);
        out = std::transform(row, row + desc.Width, out, swap_red_blue);
        data += locked.Pitch;
    }
    return check(read_buffer_->UnlockRect(), "unlock readback");
}

bool Renderer::readback(const Target& target, std::vector<std::uint32_t>& pixels) {
    return read_surface(target.surface.Get(), pixels);
}

bool Renderer::read_presented(std::vector<std::uint8_t>& rgb, std::uint32_t& width,
                              std::uint32_t& height) const {
    if (presented_pixels_.empty())
        return false;
    width = presented_width_;
    height = presented_height_;
    rgb.resize(presented_pixels_.size() * 3);
    for (std::size_t i = 0; i < presented_pixels_.size(); ++i)
        for (unsigned channel = 0; channel < 3; ++channel)
            rgb[i * 3 + channel] = static_cast<std::uint8_t>(presented_pixels_[i] >> (channel * 8));
    return true;
}

}  // namespace dream::render::dx9
