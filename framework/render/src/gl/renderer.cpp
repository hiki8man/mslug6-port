#include "dream/render/gl/renderer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <utility>

#include "dream/render/presentation.h"
#include "dream/render/tsp.h"

#include "shaders.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

namespace dream::render::gl {
namespace {

// Resolve every entry point through the current SDL context. This keeps OpenGL
// optional even on linkers without support for delay-loading opengl32.dll.
#define DREAM_GL_FUNCTIONS(X)                                    \
    X(BindTexture, decltype(&::glBindTexture))                   \
    X(BlendFunc, decltype(&::glBlendFunc))                       \
    X(Clear, decltype(&::glClear))                               \
    X(ClearColor, decltype(&::glClearColor))                     \
    X(ClearDepth, decltype(&::glClearDepth))                     \
    X(CullFace, decltype(&::glCullFace))                         \
    X(DeleteTextures, decltype(&::glDeleteTextures))             \
    X(DepthFunc, decltype(&::glDepthFunc))                       \
    X(DepthMask, decltype(&::glDepthMask))                       \
    X(Disable, decltype(&::glDisable))                           \
    X(DrawArrays, decltype(&::glDrawArrays))                     \
    X(Enable, decltype(&::glEnable))                             \
    X(FrontFace, decltype(&::glFrontFace))                       \
    X(GenTextures, decltype(&::glGenTextures))                   \
    X(GetError, decltype(&::glGetError))                         \
    X(GetIntegerv, decltype(&::glGetIntegerv))                   \
    X(GetString, decltype(&::glGetString))                       \
    X(ReadBuffer, decltype(&::glReadBuffer))                     \
    X(ReadPixels, decltype(&::glReadPixels))                     \
    X(TexImage2D, decltype(&::glTexImage2D))                     \
    X(TexParameteri, decltype(&::glTexParameteri))               \
    X(TexSubImage2D, decltype(&::glTexSubImage2D))               \
    X(Viewport, decltype(&::glViewport))                         \
    X(ActiveTexture, PFNGLACTIVETEXTUREPROC)                     \
    X(AttachShader, PFNGLATTACHSHADERPROC)                       \
    X(BindBuffer, PFNGLBINDBUFFERPROC)                           \
    X(BindBufferBase, PFNGLBINDBUFFERBASEPROC)                   \
    X(BindFramebuffer, PFNGLBINDFRAMEBUFFERPROC)                 \
    X(BindRenderbuffer, PFNGLBINDRENDERBUFFERPROC)               \
    X(BindSampler, PFNGLBINDSAMPLERPROC)                         \
    X(BindVertexArray, PFNGLBINDVERTEXARRAYPROC)                 \
    X(BlendEquation, PFNGLBLENDEQUATIONPROC)                     \
    X(BufferData, PFNGLBUFFERDATAPROC)                           \
    X(CheckFramebufferStatus, PFNGLCHECKFRAMEBUFFERSTATUSPROC)   \
    X(CompileShader, PFNGLCOMPILESHADERPROC)                     \
    X(CreateProgram, PFNGLCREATEPROGRAMPROC)                     \
    X(CreateShader, PFNGLCREATESHADERPROC)                       \
    X(DeleteFramebuffers, PFNGLDELETEFRAMEBUFFERSPROC)           \
    X(DeleteProgram, PFNGLDELETEPROGRAMPROC)                     \
    X(DeleteRenderbuffers, PFNGLDELETERENDERBUFFERSPROC)         \
    X(DeleteShader, PFNGLDELETESHADERPROC)                       \
    X(EnableVertexAttribArray, PFNGLENABLEVERTEXATTRIBARRAYPROC) \
    X(FramebufferRenderbuffer, PFNGLFRAMEBUFFERRENDERBUFFERPROC) \
    X(FramebufferTexture2D, PFNGLFRAMEBUFFERTEXTURE2DPROC)       \
    X(GenBuffers, PFNGLGENBUFFERSPROC)                           \
    X(GenFramebuffers, PFNGLGENFRAMEBUFFERSPROC)                 \
    X(GenRenderbuffers, PFNGLGENRENDERBUFFERSPROC)               \
    X(GenSamplers, PFNGLGENSAMPLERSPROC)                         \
    X(GenVertexArrays, PFNGLGENVERTEXARRAYSPROC)                 \
    X(GetProgramInfoLog, PFNGLGETPROGRAMINFOLOGPROC)             \
    X(GetProgramiv, PFNGLGETPROGRAMIVPROC)                       \
    X(GetShaderInfoLog, PFNGLGETSHADERINFOLOGPROC)               \
    X(GetShaderiv, PFNGLGETSHADERIVPROC)                         \
    X(GetUniformBlockIndex, PFNGLGETUNIFORMBLOCKINDEXPROC)       \
    X(GetUniformLocation, PFNGLGETUNIFORMLOCATIONPROC)           \
    X(LinkProgram, PFNGLLINKPROGRAMPROC)                         \
    X(RenderbufferStorage, PFNGLRENDERBUFFERSTORAGEPROC)         \
    X(SamplerParameteri, PFNGLSAMPLERPARAMETERIPROC)             \
    X(ShaderSource, PFNGLSHADERSOURCEPROC)                       \
    X(Uniform1f, PFNGLUNIFORM1FPROC)                             \
    X(Uniform1i, PFNGLUNIFORM1IPROC)                             \
    X(Uniform2f, PFNGLUNIFORM2FPROC)                             \
    X(Uniform2i, PFNGLUNIFORM2IPROC)                             \
    X(Uniform2ui, PFNGLUNIFORM2UIPROC)                           \
    X(Uniform4fv, PFNGLUNIFORM4FVPROC)                           \
    X(UniformBlockBinding, PFNGLUNIFORMBLOCKBINDINGPROC)         \
    X(UseProgram, PFNGLUSEPROGRAMPROC)                           \
    X(VertexAttribPointer, PFNGLVERTEXATTRIBPOINTERPROC)

#define DREAM_GL_DECLARE(name, type) type name = nullptr;
struct Functions {
    DREAM_GL_FUNCTIONS(DREAM_GL_DECLARE)
} api;
#undef DREAM_GL_DECLARE

bool load_functions(std::string& error) {
#define DREAM_GL_LOAD(name, type)                                         \
    api.name = reinterpret_cast<type>(SDL_GL_GetProcAddress("gl" #name)); \
    if (!api.name) {                                                      \
        error = "OpenGL entry point unavailable: gl" #name;               \
        return false;                                                     \
    }
    DREAM_GL_FUNCTIONS(DREAM_GL_LOAD)
#undef DREAM_GL_LOAD
    return true;
}
#undef DREAM_GL_FUNCTIONS

GLuint compile_shader(GLenum kind, const char* source, std::string& error) {
    const GLuint shader = api.CreateShader(kind);
    api.ShaderSource(shader, 1, &source, nullptr);
    api.CompileShader(shader);
    GLint ok = GL_FALSE;
    api.GetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok)
        return shader;
    char log[4096]{};
    api.GetShaderInfoLog(shader, sizeof log, nullptr, log);
    error = std::string("OpenGL shader compile failed: ") + log;
    api.DeleteShader(shader);
    return 0;
}

GLuint link_program(const char* vs, const char* fs, std::string& error) {
    const GLuint vertex = compile_shader(GL_VERTEX_SHADER, vs, error);
    if (!vertex)
        return 0;
    const GLuint fragment = compile_shader(GL_FRAGMENT_SHADER, fs, error);
    if (!fragment) {
        api.DeleteShader(vertex);
        return 0;
    }
    const GLuint program = api.CreateProgram();
    api.AttachShader(program, vertex);
    api.AttachShader(program, fragment);
    api.LinkProgram(program);
    api.DeleteShader(vertex);
    api.DeleteShader(fragment);
    GLint ok = GL_FALSE;
    api.GetProgramiv(program, GL_LINK_STATUS, &ok);
    if (ok)
        return program;
    char log[4096]{};
    api.GetProgramInfoLog(program, sizeof log, nullptr, log);
    error = std::string("OpenGL program link failed: ") + log;
    api.DeleteProgram(program);
    return 0;
}

void delete_target(Target& target) {
    api.DeleteFramebuffers(1, &target.framebuffer);
    api.DeleteRenderbuffers(1, &target.depth);
    api.DeleteTextures(1, &target.colour);
    target = {};
}

void unpack_rgba(std::uint32_t rgba, float* out) {
    for (unsigned i = 0; i < 4; ++i) out[i] = static_cast<float>((rgba >> (i * 8)) & 255u) / 255.0f;
}

GLint address_mode(bool clamp, bool flip, bool tiled) {
    if (clamp || !tiled)
        return GL_CLAMP_TO_EDGE;
    return flip ? GL_MIRRORED_REPEAT : GL_REPEAT;
}

void texture_storage(GLsizei width, GLsizei height, const void* rgba) {
    api.TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    api.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
}

void index_texture_storage(GLsizei width, GLsizei height, const void* indices) {
    api.TexImage2D(GL_TEXTURE_2D, 0, GL_R8, width, height, 0, GL_RED, GL_UNSIGNED_BYTE, indices);
    api.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
}

struct FogConstants {
    float table_colour[4], vertex_colour[4], clamp_min[4], clamp_max[4], params[4];
    float table[64][4];
};

struct DrawItem {
    const Polygon* polygon;
    float depth;
    bool translucent, punch_through;
};

}  // namespace

Renderer::~Renderer() {
    // The context owns the outstanding GL textures, targets, and programs.
    if (context_)
        SDL_GL_DestroyContext(context_);
}

bool Renderer::create(SDL_Window* window, bool vsync, bool validation) {
    window_ = window;
    context_ = SDL_GL_CreateContext(window_);
    if (!context_) {
        error_ = std::string("SDL_GL_CreateContext: ") + SDL_GetError();
        return false;
    }
    if (!load_functions(error_))
        return false;
    GLint major = 0, minor = 0;
    api.GetIntegerv(GL_MAJOR_VERSION, &major);
    api.GetIntegerv(GL_MINOR_VERSION, &minor);
    if (major < 3 || (major == 3 && minor < 3)) {
        error_ = "OpenGL 3.3 is required";
        return false;
    }
    if (!SDL_GL_SetSwapInterval(vsync ? 1 : 0))
        std::fprintf(stderr, "OpenGL swap interval: %s\n", SDL_GetError());
    std::printf("window: OpenGL %s on %s\n",
                reinterpret_cast<const char*>(api.GetString(GL_VERSION)),
                reinterpret_cast<const char*>(api.GetString(GL_RENDERER)));
    if (!create_shaders())
        return false;
    api.Disable(GL_DITHER);
    api.ClearColor(0, 0, 0, 1);
    api.ClearDepth(0.0);
    api.FrontFace(GL_CCW);
    api.ActiveTexture(GL_TEXTURE0);
    api.GenVertexArrays(1, &vao_);
    api.BindVertexArray(vao_);
    api.GenBuffers(1, &vertices_);
    api.BindBuffer(GL_ARRAY_BUFFER, vertices_);
    constexpr auto stride = static_cast<GLsizei>(sizeof(Vertex));
    api.VertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, stride, nullptr);
    api.VertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, stride,
                            reinterpret_cast<const void*>(offsetof(Vertex, u)));
    api.VertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride,
                            reinterpret_cast<const void*>(offsetof(Vertex, base)));
    api.VertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride,
                            reinterpret_cast<const void*>(offsetof(Vertex, offset)));
    for (GLuint i = 0; i < 4; ++i) api.EnableVertexAttribArray(i);
    api.GenBuffers(1, &fog_buffer_);
    api.BindBufferBase(GL_UNIFORM_BUFFER, 0, fog_buffer_);
    if (validation && api.GetError() != GL_NO_ERROR) {
        error_ = "OpenGL initialization generated an API error";
        return false;
    }
    return true;
}

bool Renderer::create_shaders() {
    geometry_program_ = link_program(kGeometryVertex, kGeometryFragment, error_);
    if (!geometry_program_)
        return false;
    present_program_ = link_program(kPresentVertex, kPresentFragment, error_);
    if (!present_program_)
        return false;
    api.UseProgram(geometry_program_);
    api.Uniform1i(api.GetUniformLocation(geometry_program_, "source_texture"), 0);
    api.Uniform1i(api.GetUniformLocation(geometry_program_, "palette_texture"), 1);
    api.UniformBlockBinding(geometry_program_, api.GetUniformBlockIndex(geometry_program_, "Fog"),
                            0);
    geometry_clip_ = api.GetUniformLocation(geometry_program_, "clip_rect");
    geometry_flags_ = api.GetUniformLocation(geometry_program_, "flags");
    geometry_alpha_ = api.GetUniformLocation(geometry_program_, "alpha_ref");
    geometry_tile_ = api.GetUniformLocation(geometry_program_, "sprite_tile");
    api.UseProgram(present_program_);
    api.Uniform1i(api.GetUniformLocation(present_program_, "source_texture"), 0);
    present_vertical_ = api.GetUniformLocation(present_program_, "vertical_uv");
    present_texel_ = api.GetUniformLocation(present_program_, "texel");
    present_taps_ = api.GetUniformLocation(present_program_, "taps");
    return true;
}

bool Renderer::resize_target(Target& target, std::uint32_t width, std::uint32_t height) {
    if (target.width == width && target.height == height)
        return true;
    Target next{width, height};
    const auto w = static_cast<GLsizei>(width);
    const auto h = static_cast<GLsizei>(height);
    api.GenFramebuffers(1, &next.framebuffer);
    api.BindFramebuffer(GL_FRAMEBUFFER, next.framebuffer);
    api.GenTextures(1, &next.colour);
    api.BindTexture(GL_TEXTURE_2D, next.colour);
    texture_storage(w, h, nullptr);
    api.FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, next.colour, 0);
    api.GenRenderbuffers(1, &next.depth);
    api.BindRenderbuffer(GL_RENDERBUFFER, next.depth);
    api.RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, w, h);
    api.FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, next.depth);
    if (api.CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        delete_target(next);
        error_ = "OpenGL colour/depth framebuffer is incomplete";
        return false;
    }
    delete_target(target);
    target = next;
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

unsigned Renderer::sampler(std::uint32_t tsp, bool tiled) {
    const auto key = tsp_sampler_key(tsp) | (tiled ? 64u : 0u);
    auto& state = samplers_[key];
    if (!state) {
        api.GenSamplers(1, &state);
        const GLint filter = tsp_filter_mode(tsp) ? GL_LINEAR : GL_NEAREST;
        api.SamplerParameteri(state, GL_TEXTURE_MIN_FILTER, filter);
        api.SamplerParameteri(state, GL_TEXTURE_MAG_FILTER, filter);
        api.SamplerParameteri(state, GL_TEXTURE_WRAP_S,
                              address_mode(tsp_clamp_u(tsp) != 0, tsp_flip_u(tsp) != 0, tiled));
        api.SamplerParameteri(state, GL_TEXTURE_WRAP_T,
                              address_mode(tsp_clamp_v(tsp) != 0, tsp_flip_v(tsp) != 0, tiled));
    }
    return state;
}

void Renderer::evict_textures(std::size_t target, bool force) {
    constexpr std::size_t kEvictThreshold = 8192 * 3 / 4;
    constexpr std::uint64_t kEvictGraceFrames = 120;
    if (textures_.empty() || target == 0)
        return;
    const auto erase_key = [&](std::uint64_t key) {
        if (auto it = textures_.find(key); it != textures_.end()) {
            if (it->second.image)
                api.DeleteTextures(1, &it->second.image);
            textures_.erase(it);
        }
    };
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
        for (const auto key : stale) erase_key(key);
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
        erase_key(key);
    }
}

Renderer::Binding Renderer::texture(const SpriteAtlas::Entry& source) {
    constexpr std::size_t kMaxTextures = 8192;
    const bool gpu_pal =
        source.valid && is_gpu_palette_eligible(source.info, source.needs_transform);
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
        entry.dirty = false;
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
                ++failed;
                return {};
            }
            if (source.needs_transform)
                transform_.apply(info, hash, decoded_pixels_);
            const auto w = static_cast<GLsizei>(info.width);
            const auto h = static_cast<GLsizei>(info.height);
            if (entry.image) {
                api.BindTexture(GL_TEXTURE_2D, entry.image);
                if (entry.gpu_palette)
                    api.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RED, GL_UNSIGNED_BYTE,
                                      decoded_indices_.data());
                else
                    api.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE,
                                      decoded_pixels_.data());
            } else {
                api.GenTextures(1, &entry.image);
                api.BindTexture(GL_TEXTURE_2D, entry.image);
                if (entry.gpu_palette)
                    index_texture_storage(w, h, decoded_indices_.data());
                else
                    texture_storage(w, h, decoded_pixels_.data());
            }
            entry.hash = hash;
            ++decoded;
        }
    }
    return {entry.image, source.tiled, entry.gpu_palette, entry.hash, key};
}

void Renderer::prepare_textures(const Frame& frame) {
    constexpr std::size_t kEvictThreshold = 8192 * 3 / 4;
    constexpr std::size_t kMaxRoutineEvictions = 8;
    ++frame_index_;
    bindings_.clear();
    if (textures_.size() > kEvictThreshold || ((frame_index_ & 15u) == 0 && !textures_.empty()))
        evict_textures(kMaxRoutineEvictions, false);
    for (std::size_t i = 0; i < joined_atlas_.image_count(); ++i) {
        const auto& source = joined_atlas_.image(i);
        if (i == joined_images_.size())
            joined_images_.emplace_back();
        auto& dest = joined_images_[i];
        const auto w = static_cast<GLsizei>(source.width);
        const auto h = static_cast<GLsizei>(source.height);
        if (!dest.image) {
            api.GenTextures(1, &dest.image);
            dest.width = dest.height = 0;
        }
        api.BindTexture(GL_TEXTURE_2D, dest.image);
        if (dest.width != source.width || dest.height != source.height) {
            texture_storage(w, h, source.pixels.data());
            dest.width = source.width;
            dest.height = source.height;
        } else {
            api.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE,
                              source.pixels.data());
        }
        if (api.GetError() != GL_NO_ERROR) {
            api.DeleteTextures(1, &dest.image);
            dest = {};
            joined_atlas_.drop_image(i);
            ++failed;
        }
    }
    if (joined_atlas_.size() || linear_atlas_.size()) {
        atlas_.prepare(frame, vram_, palette_, transform_, [&](const Polygon& p) {
            return joined_atlas_.find(p.first) != nullptr || linear_atlas_.find(p.first) != nullptr;
        });
    } else {
        atlas_.prepare(frame, vram_, palette_, transform_);
    }
    // Both atlases use RGBA8 pages. Reuse the same pool when switching filters.
    static_assert(LinearSpriteAtlas::kSide == SpriteAtlas::kSide);
    constexpr GLsizei side = SpriteAtlas::kSide;
    const auto page_count = atlas_.page_count() + linear_atlas_.page_count();
    for (std::size_t i = 0; i < page_count; ++i) {
        const auto pixels =
            i < atlas_.page_count() ? atlas_.page(i) : linear_atlas_.page(i - atlas_.page_count());
        if (i == atlas_images_.size()) {
            GLuint image = 0;
            api.GenTextures(1, &image);
            api.BindTexture(GL_TEXTURE_2D, image);
            texture_storage(side, side, pixels.data());
            atlas_images_.push_back(image);
        } else {
            api.BindTexture(GL_TEXTURE_2D, atlas_images_[i]);
            api.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, side, side, GL_RGBA, GL_UNSIGNED_BYTE,
                              pixels.data());
        }
    }
    for (const auto& [key, entry] : atlas_.entries()) {
        if (!entry.packed()) {
            bindings_[key] = texture(entry);
            continue;
        }
        bindings_[key] = {atlas_images_[entry.page], false, false, entry.hash, 0, entry.tile};
        ++decoded;
    }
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

bool Renderer::render(Target& target, Frame& frame, float alpha_ref, const FogSettings& fog,
                      const std::function<void()>& textures_ready) {
    api.ActiveTexture(GL_TEXTURE0);
    const bool linear_join = linear_level && frame.sprite_linear_join;
    joined_atlas_.prepare(frame, vram_, palette_, linear_join);
    linear_atlas_.prepare(frame, vram_, palette_, linear_join ? 0u : linear_level);
    prepare_textures(frame);
    if (textures_ready)
        textures_ready();
    api.BindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
    api.Viewport(0, 0, static_cast<GLsizei>(target.width), static_cast<GLsizei>(target.height));
    api.Disable(GL_SCISSOR_TEST);
    api.DepthMask(GL_TRUE);
    api.Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (frame.vertices.empty())
        return true;

    api.BindVertexArray(vao_);
    api.BindBuffer(GL_ARRAY_BUFFER, vertices_);
    const auto vertices =
        joined_atlas_.size() ? joined_atlas_.vertices(frame) : linear_atlas_.vertices(frame);
    api.BufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size_bytes()), vertices.data(),
                   GL_STREAM_DRAW);
    api.UseProgram(geometry_program_);
    api.Uniform1f(geometry_alpha_, alpha_ref);

    FogConstants constants{};
    unpack_rgba(fog.table_colour, constants.table_colour);
    unpack_rgba(fog.vertex_colour, constants.vertex_colour);
    unpack_rgba(fog.clamp_min, constants.clamp_min);
    unpack_rgba(fog.clamp_max, constants.clamp_max);
    std::swap(constants.clamp_min[0], constants.clamp_min[2]);
    std::swap(constants.clamp_max[0], constants.clamp_max[2]);
    constants.params[0] = fog.density;
    for (unsigned i = 0; i < fog.factor.size(); ++i) {
        constants.table[i / 2][(i & 1u) * 2] = static_cast<float>(fog.factor[i]) / 255.0f;
        constants.table[i / 2][(i & 1u) * 2 + 1] = static_cast<float>(fog.delta[i]) / 255.0f;
    }
    api.BindBuffer(GL_UNIFORM_BUFFER, fog_buffer_);
    api.BufferData(GL_UNIFORM_BUFFER, sizeof constants, &constants, GL_STREAM_DRAW);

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

    constexpr GLenum src_factors[]{GL_ZERO,      GL_ONE,
                                   GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
                                   GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                   GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
    constexpr GLenum dst_factors[]{GL_ZERO,      GL_ONE,
                                   GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR,
                                   GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA,
                                   GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA};
    api.Enable(GL_DEPTH_TEST);
    api.Disable(GL_BLEND);
    api.Disable(GL_CULL_FACE);
    api.BlendEquation(GL_FUNC_ADD);
    api.ActiveTexture(GL_TEXTURE1);
    if (!palette_texture_) {
        api.GenTextures(1, &palette_texture_);
        api.BindTexture(GL_TEXTURE_2D, palette_texture_);
        texture_storage(1024, 1, palette_.data());
        api.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        api.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        api.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        api.TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        palette_dirty_ = false;
    } else {
        api.BindTexture(GL_TEXTURE_2D, palette_texture_);
        if (palette_dirty_) {
            api.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1024, 1, GL_RGBA, GL_UNSIGNED_BYTE,
                              palette_.data());
            palette_dirty_ = false;
        }
    }
    api.BindSampler(1, 0);
    api.ActiveTexture(GL_TEXTURE0);
    api.BindTexture(GL_TEXTURE_2D, 0);
    api.BindSampler(0, 0);
    GLuint bound_image = 0, bound_sampler = 0;
    GLuint depth_func = 8, cull_mode = 0, blend_factors = 64, mode = ~0u, clip_mode = ~0u;
    bool depth_write = true, blended = false;
    std::array<float, 4> clip{};
    api.Uniform4fv(geometry_clip_, 1, clip.data());
    std::array<float, 4> tile{};
    api.Uniform4fv(geometry_tile_, 1, tile.data());
    const auto sprite_sampler = linear_atlas_.size() ? sampler(0, false) : 0;
    const auto joined_sampler =
        joined_atlas_.size() ? sampler(JoinedSpriteAtlas::kSamplerTsp, false) : 0;
    for (const auto& item : items) {
        const auto& p = *item.polygon;
        const GLuint next_depth_func = p.isp >> 29;
        const bool next_depth_write = !item.translucent && (p.isp & (1u << 26)) == 0;
        if (depth_func != next_depth_func) {
            depth_func = next_depth_func;
            api.DepthFunc(GL_NEVER + depth_func);
        }
        if (depth_write != next_depth_write) {
            depth_write = next_depth_write;
            api.DepthMask(depth_write ? GL_TRUE : GL_FALSE);
        }
        const GLuint next_cull = (p.isp >> 27) & 3u;
        if (cull_mode != next_cull) {
            cull_mode = next_cull;
            if (cull_mode < 2) {
                api.Disable(GL_CULL_FACE);
            } else {
                api.Enable(GL_CULL_FACE);
                api.CullFace(cull_mode == 2 ? GL_FRONT : GL_BACK);
            }
        }
        if (blended != item.translucent) {
            blended = item.translucent;
            if (blended)
                api.Enable(GL_BLEND);
            else
                api.Disable(GL_BLEND);
        }
        if (blended) {
            const auto src = tsp_src_instr(p.tsp);
            const auto dst = tsp_dst_instr(p.tsp);
            const auto factors = src * 8u + dst;
            if (blend_factors != factors) {
                blend_factors = factors;
                api.BlendFunc(src_factors[src], dst_factors[dst]);
            }
        }
        Binding binding{};
        GLuint next_sampler = 0;
        if (const auto* joined = joined_sampler ? joined_atlas_.find(p.first) : nullptr) {
            binding.image = joined_images_[joined->image].image;
            next_sampler = joined_sampler;
        } else if (const auto* sprite = sprite_sampler ? linear_atlas_.find(p.first) : nullptr) {
            binding.image = atlas_images_[atlas_.page_count() + sprite->page];
            binding.tile = sprite->tile;
            next_sampler = sprite_sampler;
        } else if (p.pcw & 8u) {
            if (const auto it = bindings_.find(SpriteAtlas::key(p)); it != bindings_.end()) {
                binding = it->second;
                // A texture can have both point and linear draws in one frame.
                if (binding.image) {
                    const auto sampler_tsp = binding.gpu_palette ? (p.tsp & ~(3u << 13)) : p.tsp;
                    next_sampler = sampler(sampler_tsp, binding.tiled);
                }
            }
        }
        if (bound_image != binding.image) {
            bound_image = binding.image;
            api.BindTexture(GL_TEXTURE_2D, bound_image);
        }
        if (bound_sampler != next_sampler) {
            bound_sampler = next_sampler;
            api.BindSampler(0, bound_sampler);
        }
        if (tile != binding.tile) {
            tile = binding.tile;
            api.Uniform4fv(geometry_tile_, 1, tile.data());
        }

        GLuint next_mode = tsp_shading_instruction(p.tsp) | (tsp_fog_control(p.tsp) << 7);
        next_mode |= binding.image ? 4u : 0u;
        next_mode |= tsp_ignore_texture_alpha(p.tsp) ? 8u : 0u;
        next_mode |= (p.pcw & 4u) ? 16u : 0u;
        next_mode |= item.punch_through ? 32u : 0u;
        next_mode |= tsp_use_alpha(p.tsp) ? 64u : 0u;
        next_mode |= tsp_colour_clamp(p.tsp) ? 512u : 0u;
        next_mode |= tsp_filter_mode(p.tsp) ? 1024u : 0u;
        if (binding.gpu_palette) {
            const auto fmt = static_cast<PixelFormat>((p.tcw >> 27) & 7u);
            next_mode |= (tsp_filter_mode(p.tsp) ? 2u : 1u) << 11;
            next_mode |= palette_base_from_tcw(p.tcw, fmt) << 13;
        }
        if (mode != next_mode || clip_mode != p.tile_clip) {
            mode = next_mode;
            clip_mode = p.tile_clip;
            api.Uniform2ui(geometry_flags_, mode, clip_mode);
        }
        if (clip_mode >= 2) {
            const std::array next_clip{static_cast<float>(p.clip_x0), static_cast<float>(p.clip_y0),
                                       static_cast<float>(p.clip_x1),
                                       static_cast<float>(p.clip_y1)};
            if (clip != next_clip) {
                clip = next_clip;
                api.Uniform4fv(geometry_clip_, 1, clip.data());
            }
        }
        api.DrawArrays(GL_TRIANGLE_STRIP, static_cast<GLint>(p.first),
                       static_cast<GLsizei>(p.count));
    }
    return true;
}

bool Renderer::begin_present(std::uint32_t width, std::uint32_t height) {
    if (!width || !height)
        return false;
    width_ = width;
    height_ = height;
    api.BindFramebuffer(GL_FRAMEBUFFER, 0);
    api.Disable(GL_SCISSOR_TEST);
    api.Disable(GL_DEPTH_TEST);
    api.Disable(GL_CULL_FACE);
    api.Disable(GL_BLEND);
    api.Clear(GL_COLOR_BUFFER_BIT);
    return true;
}

void Renderer::present_image(const Target* target, const std::uint32_t* pixels, std::uint32_t width,
                             std::uint32_t height, PresentationOptions presentation) {
    if (!target && !pixels)
        return;
    api.ActiveTexture(GL_TEXTURE0);
    if (target) {
        api.BindTexture(GL_TEXTURE_2D, target->colour);
    } else {
        if (!uploaded_)
            api.GenTextures(1, &uploaded_);
        api.BindTexture(GL_TEXTURE_2D, uploaded_);
        const auto w = static_cast<GLsizei>(width);
        const auto h = static_cast<GLsizei>(height);
        if (width != uploaded_width_ || height != uploaded_height_) {
            texture_storage(w, h, pixels);
            uploaded_width_ = width;
            uploaded_height_ = height;
        } else {
            api.TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        }
    }
    const auto rect = presentation.viewport(width_, height_);
    if (!rect.width || !rect.height)
        return;
    api.Viewport(static_cast<GLint>(rect.x), static_cast<GLint>(height_ - rect.y - rect.height),
                 static_cast<GLsizei>(rect.width), static_cast<GLsizei>(rect.height));
    api.BindVertexArray(vao_);
    api.UseProgram(present_program_);
    api.BindSampler(0, sampler(1u << 13, false));
    const auto crop = presentation.crop;
    // Screen bottom comes first in GL. Uploads have their first row at the top.
    api.Uniform2f(present_vertical_, target ? crop.bottom_uv() : 1.0f - crop.bottom_uv(),
                  target ? 1.0f - crop.top_uv() : crop.top_uv());
    const float w = static_cast<float>(width);
    const float h = static_cast<float>(height);
    api.Uniform2f(present_texel_, 1.0f / w, 1.0f / h);
    const float taps_x = w / static_cast<float>(rect.width);
    const float taps_y = h * crop.uv_span() / static_cast<float>(rect.height);
    api.Uniform2i(present_taps_,
                  static_cast<GLint>(std::clamp(std::ceil(taps_x - 0.05f), 1.0f, 4.0f)),
                  static_cast<GLint>(std::clamp(std::ceil(taps_y - 0.05f), 1.0f, 4.0f)));
    api.DrawArrays(GL_TRIANGLES, 0, 3);
}

bool Renderer::end_present(bool capture) {
    if (capture) {
        api.ReadBuffer(GL_BACK);
        read_pixels(width_, height_, presented_pixels_);
        presented_width_ = width_;
        presented_height_ = height_;
    }
    if (SDL_GL_SwapWindow(window_))
        return true;
    error_ = std::string("SDL_GL_SwapWindow: ") + SDL_GetError();
    return false;
}

void Renderer::read_pixels(std::uint32_t width, std::uint32_t height,
                           std::vector<std::uint32_t>& pixels) {
    pixels.resize(static_cast<std::size_t>(width) * height);
    api.ReadPixels(0, 0, static_cast<GLsizei>(width), static_cast<GLsizei>(height), GL_RGBA,
                   GL_UNSIGNED_BYTE, pixels.data());
    for (std::uint32_t y = 0; y < height / 2; ++y) {
        auto* top = pixels.data() + static_cast<std::size_t>(y) * width;
        auto* bottom = pixels.data() + static_cast<std::size_t>(height - 1 - y) * width;
        std::swap_ranges(top, top + width, bottom);
    }
}

bool Renderer::readback(const Target& target, std::vector<std::uint32_t>& pixels) {
    api.BindFramebuffer(GL_READ_FRAMEBUFFER, target.framebuffer);
    read_pixels(target.width, target.height, pixels);
    return true;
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

}  // namespace dream::render::gl
