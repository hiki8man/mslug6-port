#include "runtime/boot/boot_video.h"

#ifdef DREAM_WITH_RENDERER

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <thread>

#include "dream/render/background.h"
#include "dream/render/presentation.h"
#ifdef DREAM_WITH_DX11
#include "dream/render/dx11/renderer.h"
#endif
#ifdef DREAM_WITH_DX9
#include "dream/render/dx9/renderer.h"
#endif
#ifdef DREAM_WITH_OPENGL
#include "dream/render/gl/renderer.h"
#endif
#if defined(DREAM_WITH_DX11) || defined(DREAM_WITH_DX9) || defined(DREAM_WITH_OPENGL)
#define DREAM_HAS_SURFACE_RENDERER
#endif

namespace dream::mem {
bool consume_vram_dirty_pages(std::uint64_t out[32]) noexcept;
void mark_vram_dirty_range(std::uint32_t begin, std::uint32_t end) noexcept;
}  // namespace dream::mem

namespace dream::boot {

namespace {

const char* sprite_fallback_name(render::SpriteFallback reason) {
    using Fallback = render::SpriteFallback;
    switch (reason) {
        case Fallback::None:
            return "none";
        case Fallback::TileLayout:
            return "tile_layout";
        case Fallback::QuadGeometry:
            return "quad_geometry";
        case Fallback::TileRead:
            return "tile_read";
        case Fallback::NoPipeline:
            return "pipeline_unavailable";
        case Fallback::ImageTooLarge:
            return "image_exceeds_byte_limit";
        case Fallback::CacheByteLimit:
            return "cache_byte_limit";
        case Fallback::CacheEntryLimit:
            return "cache_entry_limit";
        case Fallback::StagingAllocation:
            return "staging_allocation";
        case Fallback::ComputeDescriptor:
            return "compute_descriptor";
        case Fallback::SamplerCreation:
            return "sampler_creation";
        case Fallback::ImageAllocation:
            return "image_allocation";
        case Fallback::SampledDescriptor:
            return "sampled_descriptor";
    }
    return "unknown";
}

struct SpriteFilterSelection {
    render::SpriteFilter algorithm = render::SpriteFilter::ScaleNxPlus;
    unsigned level = 0;
};

SpriteFilterSelection select_sprite_filter(render::vk::VideoFilter filter,
                                           render::PresentationRect viewport,
                                           std::uint32_t render_width, bool has_groups) {
    using render::vk::VideoFilter;
    if (!has_groups || !uses_sprite_tags(filter))
        return {};
    if (filter == VideoFilter::SpriteXbrzAuto)
        return {render::SpriteFilter::Xbrz,
                render::sprite_xbrz_scale(viewport, render_width, Live::kGuestWidth)};
    const auto algorithm = filter == VideoFilter::LinearSoftening
                               ? render::SpriteFilter::LinearSoftening
                               : render::SpriteFilter::ScaleNxPlus;
    return {algorithm, render_width >= 2 * Live::kGuestWidth ? 4u : 2u};
}

float integer_texture_step(render::vk::VideoFilter filter, std::uint32_t width, bool writeback) {
    if (filter != render::vk::VideoFilter::SpriteXbrzAuto || writeback)
        return 0;
    const auto integer_width = width - width % Live::kGuestWidth;
    return width == integer_width ? 0
                                  : static_cast<float>(width) / static_cast<float>(integer_width);
}

}  // namespace

std::shared_ptr<const VideoPages> VideoSnapshots::capture(dream::mem::DcMemory& memory) {
    std::uint64_t dirty[32];
    if (!dream::mem::consume_vram_dirty_pages(dirty) && pages_)
        return pages_;
    auto next = pages_ ? std::make_shared<VideoPages>(*pages_) : std::make_shared<VideoPages>();
    for (std::size_t i = 0; i < next->size(); ++i) {
        if (pages_ && !(dirty[i / 64] & (1ull << (i % 64))))
            continue;
        auto page = std::make_shared<VideoPage>();
        std::memcpy(page->data(), memory.vram() + i * kVideoPageSize, kVideoPageSize);
        (*next)[i] = std::move(page);
    }
    pages_ = std::move(next);
    return pages_;
}

bool VideoQueue::enqueue(VideoRender draw) {
    std::lock_guard lock(mutex_);
    if (closed_)
        return false;
    if (!draw.done) {
        for (auto i = jobs_.end(); i != jobs_.begin();) {
            --i;
            const auto* older = std::get_if<VideoRender>(&*i);
            if (!older || older->done)
                break;
            if (older->address == draw.address) {
                jobs_.erase(i);
                ++skipped_renders;
                break;
            }
        }
    }
    constexpr auto max_pending = kRenderTargetCount + 1;
    if (jobs_.size() >= max_pending) {
        const auto discard = std::find_if(jobs_.begin(), jobs_.end(), [](const VideoWork& job) {
            const auto* render = std::get_if<VideoRender>(&job);
            return render && !render->done;
        });
        if (discard != jobs_.end()) {
            jobs_.erase(discard);
            ++skipped_renders;
        }
    }
    jobs_.emplace_back(std::move(draw));
    ready_.notify_one();
    return true;
}

void VideoQueue::scan_out(VideoState display) {
    std::lock_guard lock(mutex_);
    if (closed_)
        return;
    // Update any pending VideoState in-place instead of erasing and re-appending it at the back:
    // under --unthrottled in heavy scenes (where render time exceeds one guest frame), moving
    // VideoState to the tail behind double-buffered VideoRender jobs perpetually starves present().
    auto existing = std::find_if(jobs_.begin(), jobs_.end(), [](const VideoWork& job) {
        return std::holds_alternative<VideoState>(job);
    });
    if (existing != jobs_.end()) {
        *existing = std::move(display);
        ++skipped_presents;
        std::array<std::uint32_t, kRenderTargetCount + 1> retained{};
        auto end = retained.begin();
        for (auto i = jobs_.end(); i != jobs_.begin();) {
            --i;
            const auto* draw = std::get_if<VideoRender>(&*i);
            if (!draw)
                continue;
            if (draw->done)
                break;
            if (std::find(retained.begin(), end, draw->address) != end) {
                i = jobs_.erase(i);
                ++skipped_renders;
            } else if (end < retained.end()) {
                *end++ = draw->address;
            }
        }
    } else {
        jobs_.emplace_back(std::move(display));
    }
    ready_.notify_one();
}

VideoQueue::TakeStatus VideoQueue::take_or_timeout(VideoWork& work, int timeout_ms) {
    std::unique_lock lock(mutex_);
    ready_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                    [&] { return closed_ || !jobs_.empty(); });
    if (!jobs_.empty()) {
        work = std::move(jobs_.front());
        jobs_.pop_front();
        return TakeStatus::Work;
    }
    return closed_ ? TakeStatus::Closed : TakeStatus::Timeout;
}

void VideoQueue::notify() {
    std::lock_guard lock(mutex_);
    ready_.notify_one();
}

bool VideoQueue::take(VideoWork& work) {
    std::unique_lock lock(mutex_);
    ready_.wait(lock, [&] { return closed_ || !jobs_.empty(); });
    if (jobs_.empty())
        return false;
    work = std::move(jobs_.front());
    jobs_.pop_front();
    return true;
}

void VideoQueue::close(bool discard) {
    std::lock_guard lock(mutex_);
    closed_ = true;
    if (discard)
        jobs_.clear();
    ready_.notify_one();
}

void VideoQueue::publish_input(const dream::maple::ControllerState& pad1,
                               const dream::maple::ControllerState& pad2, bool coin1, bool coin2) {
    std::lock_guard lock(input_mutex_);
    pressed_ |= static_cast<std::uint16_t>(input_.buttons & ~pad1.buttons);
    pressed_p2_ |= static_cast<std::uint16_t>(input_p2_.buttons & ~pad2.buttons);
    coin_pressed_ |= !coin_ && coin1;
    coin_p2_pressed_ |= !coin_p2_ && coin2;
    input_ = pad1;
    input_p2_ = pad2;
    coin_ = coin1;
    coin_p2_ = coin2;
}

dream::maple::ControllerState VideoQueue::read_input(dream::maple::ControllerState& pad2,
                                                     bool& coin1, bool& coin2) {
    std::lock_guard lock(input_mutex_);
    auto pad1 = input_;
    pad1.buttons &= static_cast<std::uint16_t>(~pressed_);
    pressed_ = 0;
    pad2 = input_p2_;
    pad2.buttons &= static_cast<std::uint16_t>(~pressed_p2_);
    pressed_p2_ = 0;
    coin1 = coin_ || coin_pressed_;
    coin_pressed_ = false;
    coin2 = coin_p2_ || coin_p2_pressed_;
    coin_p2_pressed_ = false;
    return pad1;
}

VideoStress::VideoStress() {
    if (const char* mode = std::getenv("DREAM_VIDEO_STRESS")) {
        if (!std::strcmp(mode, "present"))
            point = Point::Present;
        else if (!std::strcmp(mode, "offscreen"))
            point = Point::Offscreen;
        else if (!std::strcmp(mode, "logic"))
            point = Point::Logic;
        else if (!std::strcmp(mode, "baseline"))
            point = Point::Baseline;
    }
    if (const char* value = std::getenv("DREAM_VIDEO_STRESS_FIRST"))
        first = std::strtoull(value, nullptr, 10);
    if (const char* value = std::getenv("DREAM_VIDEO_STRESS_LAST"))
        last = std::strtoull(value, nullptr, 10);
}

void VideoStress::stall(Point stage, std::uint64_t frame) {
    if (stage == Point::Logic && frame != first + 1)
        return;
    if (point == stage && frame >= first && frame < last) {
        ++stalls;
        std::this_thread::sleep_for(delay);
    }
}

// Unlike Vulkan, the Direct3D and OpenGL backends manage their own presentation and
// target lifetimes. Keep the selected API paired with its own targets across all calls.
struct Live::Surface {
#ifdef DREAM_HAS_SURFACE_RENDERER
    template <class Renderer, class Target>
    struct Device {
        static constexpr bool has_sprite_compute =
            requires(Renderer& r) { r.set_sprite_filter(render::SpriteFilter{}, 0u); };
        Renderer api;
        bool lost() const {
            if constexpr (requires { api.device_lost(); })
                return api.device_lost();
            else
                return false;
        }
        std::array<Target, kRenderTargetCount> images;
        Target scratch;
    };
    using Devices = std::variant<
#ifdef DREAM_WITH_DX9
        Device<render::dx9::Renderer, render::dx9::Target>,
#endif
#ifdef DREAM_WITH_OPENGL
        Device<render::gl::Renderer, render::gl::Target>,
#endif
#ifdef DREAM_WITH_DX11
        Device<render::dx11::Renderer, render::dx11::Target>
#endif
        >;
    template <class R, class T>
    explicit Surface(std::in_place_type_t<R>, std::in_place_type_t<T>)
        : device(std::in_place_type<Device<R, T>>) {}
    Devices device;
    std::vector<std::uint32_t> readback;

    template <class F>
    decltype(auto) visit(F&& f) {
        return std::visit(std::forward<F>(f), device);
    }
#endif
};

Live::Live(dream::render::vk::Window& host_window) : window(host_window) {}

Live::~Live() {
#ifdef DREAM_WITH_VULKAN
    if (window.context().device())
        vkDeviceWaitIdle(window.context().device());
#endif
    imgui.destroy();
}

bool Live::start(unsigned scale_steps, bool validation, const std::string& title,
                 const Patches& patches, render::Backend backend) {
    fixed_scale_steps_ = scale_steps;
    if (!window.sdl_window() &&
        !window.create(title.c_str(), 960, 720, validation, 0.0f, backend)) {
        error = window.error();
        return false;
    }
    force_full_height_ = patches.requires_full_height();
    imgui.set_crop_448p_locked(force_full_height_);
    const auto transform = [&patches](const render::TextureInfo& texture, std::uint64_t hash,
                                      std::span<std::uint32_t> texels) {
        patches.on_texture_decoded(texture, hash, texels);
    };
#ifdef DREAM_HAS_SURFACE_RENDERER
    const auto create = [&]<class R, class T>(std::in_place_type_t<R> api,
                                              std::in_place_type_t<T> image, auto init_overlay,
                                              auto... options) {
        surface_ = std::make_unique<Surface>(api, image);
        auto& state = std::get<Surface::Device<R, T>>(surface_->device);
        auto& device = state.api;
        const bool vsync = window.present_mode() != render::vk::Window::PresentMode::Immediate;
        // Check the render target and swap chain before starting the guest. A driver can
        // create a device but still reject a required depth format or back buffer.
        const auto extent = window.drawable_extent();
        if (!device.create(window.sdl_window(), vsync, validation, options...) ||
            !device.resize_target(state.scratch, kGuestWidth, kGuestHeight) ||
            (extent.width && extent.height &&
             (!device.begin_present(extent.width, extent.height) || !device.end_present(false)))) {
            error = device.error();
            return false;
        }
        device.set_memory(vram_, transform);
        if (!init_overlay(device)) {
            error = "Overlay initialization failed";
            return false;
        }
        return true;
    };
#ifdef DREAM_WITH_DX11
    if (backend == render::Backend::Direct3D11)
        return create(std::in_place_type<render::dx11::Renderer>,
                      std::in_place_type<render::dx11::Target>,
                      [&](auto& api) { return imgui.init(window, api.device(), api.context()); });
#endif
#ifdef DREAM_WITH_DX9
    if (render::is_d3d9(backend))
        return create(
            std::in_place_type<render::dx9::Renderer>, std::in_place_type<render::dx9::Target>,
            [&](auto& api) { return imgui.init_dx9(window, api.device()); },
            backend == render::Backend::Direct3D9);
#endif
#ifdef DREAM_WITH_OPENGL
    if (backend == render::Backend::OpenGL)
        return create(std::in_place_type<render::gl::Renderer>,
                      std::in_place_type<render::gl::Target>,
                      [&](auto&) { return imgui.init_opengl(window); });
#endif
#endif
#ifdef DREAM_WITH_VULKAN
    // Render-to-texture uses the guest's pixel dimensions for VRAM writeback.
    if (!scratch_.create(window.context(), kGuestWidth, kGuestHeight)) {
        error = scratch_.error();
        return false;
    }
    if (!renderer.create(window.context(), scratch_.render_pass())) {
        error = renderer.error();
        return false;
    }
    if (!presenter.create(window.context(), window.render_pass())) {
        error = presenter.error();
        return false;
    }
    if (!imgui.init(window)) {
        error = "Vulkan overlay initialization failed";
        return false;
    }
    renderer.textures().set_texture_transform(transform);
    renderer.set_memory(vram_.data(), vram_.size(), nullptr,
                        dream::render::PaletteFormat::Argb1555);
    std::printf("window: %s\n", window.context().caps().device_name.c_str());
#endif
    return true;
}

void Live::set_crop_448p(bool enabled) {
    crop_448p = enabled && !force_full_height_;
#ifdef DREAM_WITH_VULKAN
    presenter.crop_448p = crop_448p;
#endif
    window.set_aspect_ratio(kGuestWidth, crop_448p ? 448u : kGuestHeight);
}

void Live::select_vram(const std::shared_ptr<const VideoPages>& pages) {
    if (pages == vram_pages_)
        return;
    auto changed = [&](std::size_t i) { return !vram_pages_ || (*vram_pages_)[i] != (*pages)[i]; };
    for (std::size_t i = 0; i < pages->size();) {
        if (!changed(i)) {
            ++i;
            continue;
        }
        const auto first = i;
        do {
            std::memcpy(vram_.data() + i * kVideoPageSize, (*pages)[i]->data(), kVideoPageSize);
            ++i;
        } while (i < pages->size() && changed(i));
        invalidate_textures(static_cast<std::uint32_t>(first * kVideoPageSize),
                            static_cast<std::uint32_t>(i * kVideoPageSize));
    }
    vram_pages_ = pages;
}

void Live::set_video_filter(render::vk::VideoFilter filter) {
    video_filter_ = filter;
#ifdef DREAM_WITH_VULKAN
    presenter.smooth = filter != render::vk::VideoFilter::SpriteXbrzAuto;
#endif
    if (enable_sprite_tags)
        enable_sprite_tags(uses_sprite_tags(filter));
}

bool Live::render(VideoRender& job) {
    stress.stall(VideoStress::Point::Offscreen, job.state.frame);
#ifdef DREAM_WITH_VULKAN
    if (last_draw_ && !last_draw_->wait_pending())
        return report_render_error(*last_draw_);
#endif

    select_vram(job.state.pages);
    const auto* regs = job.state.regs.data();
    const auto& stream = job.stream;
    decoder.reset();
    decoder.feed_stream(stream.data(), stream.size(), job.sprite_groups);
    auto& frame = decoder.frame();
    const bool has_background =
        dream::render::add_background(frame, regs, vram_.data(), vram_.size());
    if (has_background)
        ++backgrounds;

    if (std::getenv("DREAM_TA_SIZE_TRACE"))
        std::fprintf(stderr, "render f=%llu words=%zu polys=%zu verts=%zu first=%08x %08x %08x\n",
                     (unsigned long long)job.state.frame, stream.size(), frame.polygon_count(),
                     frame.vertices.size(), stream.size() > 0 ? stream[0] : 0u,
                     stream.size() > 1 ? stream[1] : 0u, stream.size() > 2 ? stream[2] : 0u);
    const auto format = static_cast<dream::render::PaletteFormat>(regs[0x108 / 4] & 3u);
    bool changed_palette = false;
#ifdef DREAM_HAS_SURFACE_RENDERER
    if (surface_)
        changed_palette = surface_->visit(
            [&](auto& device) { return device.api.set_palette(regs + 0x1000 / 4, format); });
#endif
#ifdef DREAM_WITH_VULKAN
    if (!surface_)
        changed_palette = renderer.textures().set_palette(regs + 0x1000 / 4, format);
#endif
    if (changed_palette)
        ++palette_changes;
    dream::render::FramebufferInfo display, target;
    const bool described = dream::render::describe_framebuffer(regs, display);
    const bool valid_target = dream::render::describe_write_framebuffer(
        regs, described ? display.width : kGuestWidth, described ? display.height : kGuestHeight,
        target);
    const bool to_texture = (regs[0x060 / 4] & 0x01000000u) != 0;
    RenderedTarget* slot =
        valid_target && !to_texture ? &target_for_write(target.address, display.address) : nullptr;
    std::function<void()> textures_ready;
    if (has_background && !job.background_patches.empty()) {
        const bool show_overscan = slot && target.width == kGuestWidth &&
                                   target.height == kGuestHeight && !crop_448p && !job.writeback;
        textures_ready = [&, show_overscan] {
            const auto& opaque =
                frame.lists[static_cast<unsigned>(dream::render::ListType::Opaque)];
            const auto lookup = [&](const render::Polygon& polygon) {
#ifdef DREAM_HAS_SURFACE_RENDERER
                if (surface_)
                    return surface_->visit(
                        [&](auto& device) { return device.api.texture_hash(polygon); });
#endif
#ifdef DREAM_WITH_VULKAN
                return renderer.texture_hash(polygon);
#else
                return std::uint64_t{0};
#endif
            };
            Patches::on_render_background(job.background_patches, frame, opaque.front(), lookup,
                                          show_overscan);
        };
    }
#ifdef DREAM_HAS_SURFACE_RENDERER
    if (surface_)
        return surface_->visit([&](auto& device) {
            return render_surface(device, job, frame, target, slot, valid_target, to_texture,
                                  textures_ready);
        });
#endif
#ifdef DREAM_WITH_VULKAN
    geometry.alpha_ref = static_cast<float>(regs[0x11C / 4] & 0xFFu) / 255.0f;
    dream::render::describe_fog(regs, geometry.fog);
    using render::vk::VideoFilter;
    const auto requested_filter = video_filter_;
    const bool xbrz_requested = requested_filter == VideoFilter::SpriteXbrzAuto;
    unsigned requested_sprite_level = 0;
    renderer.filter_sprites = false;
    geometry.integer_texture_step = 0.0f;
    auto* draw_image = &scratch_;
    std::unique_ptr<render::vk::Offscreen> resized;
    if (slot) {
        const auto extent = window.extent();
        const auto viewport = render::fit_presentation(extent.width, extent.height, kGuestWidth,
                                                       crop_448p ? 448u : kGuestHeight);
        const auto steps = render::render_scale_steps(viewport.width, kGuestWidth, xbrz_requested,
                                                      fixed_scale_steps_);
        const auto width = kGuestWidth * steps / 2;
        const auto height = kGuestHeight * steps / 2;
        draw_image = slot->image.get();
        if (!draw_image || draw_image->width() != width || draw_image->height() != height) {
            resized = std::make_unique<render::vk::Offscreen>();
            if (!resized->create(window.context(), width, height)) {
                report_render_error(*resized);
                if (!draw_image)
                    return false;
                resized.reset();
            } else {
                // Window submissions may still be sampling the old target after its draw fence.
                if (draw_image && vkQueueWaitIdle(window.context().queue()) != VK_SUCCESS)
                    return false;
                draw_image = resized.get();
            }
        }
        const auto filter = select_sprite_filter(requested_filter, viewport, draw_image->width(),
                                                 !job.sprite_groups.empty());
        requested_sprite_level = filter.level;
        if (filter.level) {
            renderer.filter_sprites =
                renderer.textures().prepare_sprite_filter(filter.algorithm, filter.level);
            if (!renderer.filter_sprites)
                set_video_filter(VideoFilter::Original);
        }
        geometry.integer_texture_step =
            integer_texture_step(video_filter_, draw_image->width(), job.writeback != nullptr);
    }
    auto& image = *draw_image;
    if (!image.render(renderer, frame, geometry, valid_target && job.writeback, textures_ready))
        return report_render_error(image);
    last_draw_ = &image;
    ++rendered;
    if (slot) {
        if (resized) {
            if (slot->image)
                presenter.release_external(slot->image->colour_view());
            slot->image = std::move(resized);
            if (shown_target_ == slot) {
                shown.width = image.width();
                shown.height = image.height();
            }
        }
        slot->width = image.width();
        slot->height = image.height();
        slot->address = target.address;
        slot->last_render = rendered;
        slot->guest_frame = job.state.frame;
        slot->stream = std::move(job.stream);
        slot->sprite_groups = std::move(job.sprite_groups);
        const auto fallbacks = renderer.sprite_fallbacks();
        slot->sprite_fallbacks.assign(fallbacks.begin(), fallbacks.end());
        slot->sprite_cache = renderer.textures().sprite_cache_stats();
        slot->filtered_sprite_quads = renderer.filtered_sprite_quads();
        slot->requested_sprite_level = requested_sprite_level;
        slot->active_sprite_level = renderer.filter_sprites ? slot->sprite_cache.level : 0;
        slot->sprite_filter = requested_filter;
    }
    if (valid_target && job.writeback)
        write_back(target, image.pixels(), image.width(), image.height(), *job.writeback,
                   to_texture);
    return true;
#else
    return false;
#endif
}

#ifdef DREAM_HAS_SURFACE_RENDERER
template <class Device>
bool Live::render_surface(Device& device, VideoRender& job, render::Frame& frame,
                          const render::FramebufferInfo& target, RenderedTarget* slot,
                          bool valid_target, bool to_texture,
                          const std::function<void()>& textures_ready) {
    auto& api = device.api;
    // An unavailable classic D3D9 device will be reset on the next present.
    // Leave VRAM unchanged and release any synchronous writeback waiter.
    if (device.lost())
        return true;
    auto& image =
        slot ? device.images[static_cast<std::size_t>(slot - targets_.data())] : device.scratch;
    const auto requested_filter = video_filter_;
    const bool xbrz = requested_filter == render::vk::VideoFilter::SpriteXbrzAuto;
    unsigned steps = 2;
    render::PresentationRect viewport;
    if (slot) {
        const auto extent = window.drawable_extent();
        viewport = render::fit_presentation(extent.width, extent.height, kGuestWidth,
                                            crop_448p ? 448u : kGuestHeight);
        steps = render::render_scale_steps(viewport.width, kGuestWidth, xbrz, fixed_scale_steps_);
    }
    const auto width = kGuestWidth * steps / 2;
    const auto height = kGuestHeight * steps / 2;
    const auto filter =
        select_sprite_filter(requested_filter, viewport, width, slot && !job.sprite_groups.empty());
    const auto* regs = job.state.regs.data();
    const auto alpha_ref = static_cast<float>(regs[0x11C / 4] & 0xFFu) / 255.0f;
    render::FogSettings fog{};
    render::describe_fog(regs, fog);
    const auto draw = [&] {
        if (!api.resize_target(image, width, height))
            return false;
        if constexpr (Device::has_sprite_compute) {
            api.set_sprite_filter(filter.algorithm, filter.level);
            const float step =
                slot ? integer_texture_step(requested_filter, width, job.writeback != nullptr) : 0;
            return api.render(image, frame, alpha_ref, fog, step, textures_ready);
        } else {
            api.linear_softening = filter.level && !job.writeback &&
                                   requested_filter == render::vk::VideoFilter::LinearSoftening;
            return api.render(image, frame, alpha_ref, fog, textures_ready);
        }
    };
    if (!draw()) {
        if (device.lost())
            return true;
        error = api.error();
        std::fprintf(stderr, "render: %s\n", error.c_str());
        return false;
    }
    ++rendered;
    if (slot) {
        slot->address = target.address;
        slot->last_render = rendered;
        slot->guest_frame = job.state.frame;
        slot->stream = std::move(job.stream);
        slot->sprite_groups = std::move(job.sprite_groups);
        slot->width = image.width;
        slot->height = image.height;
        if constexpr (Device::has_sprite_compute) {
            const auto fallbacks = api.sprite_fallbacks();
            slot->sprite_fallbacks.assign(fallbacks.begin(), fallbacks.end());
            slot->sprite_cache = api.sprite_cache_stats();
            slot->active_sprite_level = filter.level;
        } else {
            slot->active_sprite_level = api.linear_softening ? filter.level : 0;
        }
        slot->requested_sprite_level = filter.level;
        slot->filtered_sprite_quads = api.filtered_sprite_quads();
        slot->sprite_filter = requested_filter;
        if (shown_target_ == slot) {
            shown.width = image.width;
            shown.height = image.height;
        }
    }
    if (valid_target && job.writeback) {
        if (!api.readback(image, surface_->readback)) {
            if (device.lost())
                return true;
            error = api.error();
            std::fprintf(stderr, "readback: %s\n", error.c_str());
            return false;
        }
        write_back(target, surface_->readback.data(), image.width, image.height, *job.writeback,
                   to_texture);
    }
    return true;
}
#endif

#ifdef DREAM_WITH_VULKAN
bool Live::report_render_error(const dream::render::vk::Offscreen& image) {
    if (!reported_error) {
        reported_error = true;
        std::fprintf(stderr, "render: %s\n", image.error().c_str());
    }
    return false;
}
#endif

Live::RenderedTarget* Live::rendered_target(std::uint32_t address) {
    for (auto& slot : targets_) {
        if (slot.last_render && slot.address == address)
            return &slot;
    }
    return nullptr;
}

Live::RenderedTarget& Live::target_for_write(std::uint32_t address, std::uint32_t scanout) {
    if (auto* slot = rendered_target(address))
        return *slot;
    RenderedTarget* oldest = nullptr;
    for (auto& slot : targets_) {
        if (!slot.last_render)
            return slot;
        if (&slot != shown_target_ && slot.address != scanout &&
            (!oldest || slot.last_render < oldest->last_render))
            oldest = &slot;
    }
    return *oldest;
}

const std::uint32_t* Live::frame_pixels() {
    if (!shown_target_)
        return pixels.data();
#ifdef DREAM_HAS_SURFACE_RENDERER
    if (surface_) {
        const auto i = static_cast<std::size_t>(shown_target_ - targets_.data());
        const bool ok = surface_->visit([&](auto& device) {
            return device.api.readback(device.images[i], surface_->readback);
        });
        return ok ? surface_->readback.data() : nullptr;
    }
#endif
#ifdef DREAM_WITH_VULKAN
    auto& image = *shown_target_->image;
    return image.readback() ? image.pixels() : nullptr;
#else
    return nullptr;
#endif
}

void Live::invalidate_textures(std::uint32_t begin, std::uint32_t end) {
#ifdef DREAM_HAS_SURFACE_RENDERER
    if (surface_) {
        surface_->visit([&](auto& device) { device.api.invalidate_range(begin, end); });
        return;
    }
#endif
#ifdef DREAM_WITH_VULKAN
    renderer.textures().invalidate_range(begin, end);
#endif
}

void Live::write_back(const dream::render::FramebufferInfo& target, const std::uint32_t* source,
                      std::uint32_t width, std::uint32_t height, dream::mem::DcMemory& memory,
                      bool to_texture) {
    const auto w = to_texture ? std::min(target.width, width) : width;
    const auto h = to_texture ? std::min(target.height, height) : height;
    if (!dream::render::encode_framebuffer(target, source, w, h, memory.vram(),
                                           dream::mem::DcMemory::kVramSize, width))
        return;
    if (to_texture)
        ++texture_renders;
    else
        ++written_back;
    const std::uint32_t bytes =
        (target.width + target.modulus) * target.height * bytes_per_written_pixel(target);
    dream::mem::mark_vram_dirty_range(target.address, target.address + bytes);
    if (to_texture || !std::getenv("DREAM_NO_WRITEBACK_INVALIDATE"))
        invalidate_textures(target.address, target.address + bytes);
}

dream::render::vk::ImGuiOverlay::Actions Live::present(const VideoState& display,
                                                       std::uint64_t guest_cycles,
                                                       unsigned requests, bool show_menu) {
    dream::render::vk::ImGuiOverlay::Actions actions{};
    guest_frame = display.frame;
    if (requests & VideoQueue::ToggleFps) {
        show_fps = !show_fps;
        fps_mark = {};
    }
    pending_requests_ |= requests & (VideoQueue::Screenshot | VideoQueue::Capture);
    update_counter(guest_cycles);

    dream::render::FramebufferInfo fb;
    const bool described = dream::render::describe_framebuffer(display.regs.data(), fb);

    have_frame = false;
    shown_target_ = described && fb.enabled && !fb.blanked ? rendered_target(fb.address) : nullptr;
    if (fb.blanked) {
        shown = fb;
        if (!described) {
            shown.width = kGuestWidth;
            shown.height = kGuestHeight;
        }
        have_frame = true;
    } else if (shown_target_) {
        shown = fb;
        shown.width = shown_target_->width;
        shown.height = shown_target_->height;
        have_frame = true;
    } else if (described && fb.enabled) {
        select_vram(display.pages);
        if (dream::render::decode_framebuffer(fb, vram_.data(), vram_.size(), pixels)) {
            shown = fb;
            have_frame = true;
            ++decoded_frames;
        }
    }
    if (!have_frame)
        return actions;

    stress.stall(VideoStress::Point::Present, display.frame);
    const auto next = presented + 1;
    const bool capture_presented =
        shot_presented && ((pending_requests_ & (VideoQueue::Screenshot | VideoQueue::Capture)) ||
                           (screenshot_at && next == screenshot_at) ||
                           (screenshot_every && next >= screenshot_next &&
                            next >= (screenshot_at ? screenshot_at : 0)) ||
                           (capture_at && next == capture_at));
    const auto draw = draw_window(show_menu, false, capture_presented);
    if (!draw)
        return actions;
    actions = *draw;
    ++presented;
    if (pending_requests_ & VideoQueue::Screenshot)
        screenshot();
    if (pending_requests_ & VideoQueue::Capture)
        capture(display);
    pending_requests_ = 0;
    if (screenshot_at && presented == screenshot_at)
        screenshot();
    if (screenshot_every && presented >= screenshot_next && presented > 0 &&
        presented >= (screenshot_at ? screenshot_at : 0)) {
        screenshot_next = presented + screenshot_every;
        screenshot();
    }
    if (capture_at && presented == capture_at)
        capture(display);
    return actions;
}

dream::render::vk::ImGuiOverlay::Actions Live::present_paused(bool show_menu, unsigned requests) {
    if (requests & VideoQueue::ToggleFps) {
        show_fps = !show_fps;
        fps_mark = {};
    }
    return draw_window(show_menu, true, false).value_or(render::vk::ImGuiOverlay::Actions{});
}

std::optional<render::vk::ImGuiOverlay::Actions> Live::draw_window(bool show_menu, bool paused,
                                                                   bool capture_presented) {
#ifdef DREAM_HAS_SURFACE_RENDERER
    if (surface_) {
        const auto extent = window.drawable_extent();
        if (!extent.width || !extent.height)
            return std::nullopt;
        return surface_->visit(
            [&]<class Device>(Device& device) -> std::optional<render::vk::ImGuiOverlay::Actions> {
                auto& api = device.api;
#ifdef DREAM_WITH_DX9_CLASSIC
                if constexpr (requires { api.device_lost(); }) {
                    // Reset only between frames on the SDL/device thread. The pending
                    // scanout may point at a GPU target invalidated by this reset.
                    if (device.lost()) {
                        const auto release = [&] {
                            imgui.before_dx9_reset();
                            device.images = {};
                            device.scratch = {};
                            targets_ = {};
                            if (shown_target_) {
                                shown_target_ = nullptr;
                                have_frame = false;
                            }
                        };
                        if (!api.prepare_frame(extent.width, extent.height, release,
                                               [&] { return imgui.after_dx9_reset(); })) {
                            if (device.lost())
                                return std::nullopt;
                            throw std::runtime_error(api.error());
                        }
                    }
                }
#endif
                if (!api.begin_present(extent.width, extent.height)) {
                    if (device.lost())
                        return std::nullopt;
                    throw std::runtime_error(api.error());
                }
                const auto* target =
                    shown_target_
                        ? &device.images[static_cast<std::size_t>(shown_target_ - targets_.data())]
                        : nullptr;
                const auto* source =
                    have_frame && !shown.blanked && !pixels.empty() ? pixels.data() : nullptr;
                if constexpr (Device::has_sprite_compute)
                    api.present_image(target, source, shown.width, shown.height, crop_448p,
                                      video_filter_ != render::vk::VideoFilter::SpriteXbrzAuto);
                else
                    api.present_image(target, source, shown.width, shown.height, crop_448p);
#ifdef DREAM_WITH_VULKAN
                const auto actions = imgui.draw_overlay(
                    VK_NULL_HANDLE, {show_menu, paused, show_fps, fps_shown, speed_shown});
#else
                const auto actions =
                    imgui.draw_overlay({show_menu, paused, show_fps, fps_shown, speed_shown});
#endif
                if (!api.end_present(capture_presented)) {
                    if (device.lost())
                        return std::nullopt;
                    throw std::runtime_error(api.error());
                }
                return actions;
            });
    }
#endif
#ifdef DREAM_WITH_VULKAN
    (void)capture_presented;
    std::uint32_t image = 0;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    using FrameStatus = dream::render::vk::Window::FrameStatus;
    const auto status = window.begin_frame(image, cmd, paused ? 16'000'000 : 5'000'000);
    if (status != FrameStatus::Ready) {
        if (status == FrameStatus::Recreate)
            window.recreate_swapchain();
        return std::nullopt;
    }
    bool draw_frame = false;
    if (shown_target_) {
        draw_frame =
            presenter.bind_external(shown_target_->image->colour_view(), shown.width, shown.height);
    } else if (have_frame && !shown.blanked && !pixels.empty()) {
        draw_frame = presenter.upload(cmd, pixels.data(), shown.width, shown.height);
    }
    VkClearValue clears[2]{};
    clears[0].color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    clears[1].depthStencil = {0.0f, 0};
    VkRenderPassBeginInfo rpbi{};
    rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    rpbi.renderPass = window.render_pass();
    rpbi.framebuffer = window.framebuffer(image);
    rpbi.renderArea.extent = window.extent();
    rpbi.clearValueCount = 2;
    rpbi.pClearValues = clears;
    vkCmdBeginRenderPass(cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
    if (draw_frame)
        presenter.draw(cmd, window.extent(), {kGuestWidth, crop_448p ? 448u : kGuestHeight}, "");
    const auto actions =
        imgui.draw_overlay(cmd, {show_menu, paused, show_fps, fps_shown, speed_shown});
    vkCmdEndRenderPass(cmd);
    if (!window.end_frame(image))
        window.recreate_swapchain();
    return actions;
#else
    return std::nullopt;
#endif
}

void Live::read_controls(dream::maple::ControllerState& pad1, dream::maple::ControllerState& pad2,
                         bool& coin1, bool& coin2) const {
    using dream::render::vk::ArcadeAction;
    auto read_player = [&](ArcadeAction base, bool include_sys) {
        const auto u = static_cast<unsigned>(base);
        const auto held_a = [&](unsigned off) {
            return window.arcade_held(static_cast<ArcadeAction>(u + off));
        };
        std::uint16_t held = 0;
        if (held_a(0))
            held |= dream::maple::kUp;
        if (held_a(1))
            held |= dream::maple::kDown;
        if (held_a(2))
            held |= dream::maple::kLeft;
        if (held_a(3))
            held |= dream::maple::kRight;
        if (held_a(4))
            held |= dream::maple::kA;
        if (held_a(5))
            held |= dream::maple::kB;
        if (held_a(6))
            held |= dream::maple::kC;
        if (held_a(7))
            held |= dream::maple::kX;
        if (held_a(8))
            held |= dream::maple::kY;
        if (held_a(9))
            held |= dream::maple::kZ;
        if (held_a(10))
            held |= dream::maple::kStart;
        if (include_sys) {
            if (window.arcade_held(ArcadeAction::SysService))
                held |= static_cast<std::uint16_t>(1u << 14);
            if (window.arcade_held(ArcadeAction::SysTest))
                held |= static_cast<std::uint16_t>(1u << 15);
        }
        dream::maple::ControllerState st{};
        st.buttons = static_cast<std::uint16_t>(0xFFFFu & ~held);
        return st;
    };
    pad1 = read_player(ArcadeAction::P1Up, true);
    pad2 = read_player(ArcadeAction::P2Up, false);
    coin1 = window.arcade_held(ArcadeAction::P1Coin);
    coin2 = window.arcade_held(ArcadeAction::P2Coin);
}

void Live::load_arcade_input() {
    auto map = dream::render::vk::ArcadeInputMap::defaults();
    if (!bindings_path.empty()) {
        std::ifstream in(bindings_path, std::ios::binary);
        if (in) {
            std::string text((std::istreambuf_iterator<char>(in)), {});
            map = dream::render::vk::ArcadeInputMap::from_text(text);
        }
    }
    window.set_arcade_input(map);
    imgui.sync_arcade_input(map);
}

void Live::save_arcade_input() {
    if (bindings_path.empty())
        return;
    std::ofstream out(bindings_path, std::ios::binary | std::ios::trunc);
    if (out)
        out << window.arcade_input().to_text();
}

void Live::update_counter(std::uint64_t guest_cycles) {
    const auto now = std::chrono::steady_clock::now();
    const double guest_s = static_cast<double>(guest_cycles) / 200e6;
    if (fps_mark == std::chrono::steady_clock::time_point{}) {
        fps_mark = now;
        fps_frames_at_mark = presented;
        fps_guest_at_mark = guest_s;
        return;
    }
    const double elapsed = std::chrono::duration<double>(now - fps_mark).count();
    if (elapsed < 0.5)
        return;
    fps_shown = static_cast<double>(presented - fps_frames_at_mark) / elapsed;
    speed_shown = (guest_s - fps_guest_at_mark) / elapsed;
    fps_mark = now;
    fps_frames_at_mark = presented;
    fps_guest_at_mark = guest_s;
}

void Live::screenshot() {
    char name[64];
    std::snprintf(name, sizeof name, "screenshot-%03u.ppm", screenshots++);
    screenshot_to(name);
    std::printf("wrote %s: presented frame %llu, guest frame %llu\n", name,
                static_cast<unsigned long long>(presented),
                static_cast<unsigned long long>(guest_frame));
}

void Live::screenshot_to(const std::string& name) {
    if (shot_presented) {
        std::vector<std::uint8_t> px;
        std::uint32_t w = 0, h = 0;
        bool read = false;
#ifdef DREAM_HAS_SURFACE_RENDERER
        if (surface_)
            read =
                surface_->visit([&](auto& device) { return device.api.read_presented(px, w, h); });
#endif
#ifdef DREAM_WITH_VULKAN
        if (!surface_)
            read = window.read_pixels(px, w, h);
#endif
        if (read) {
            if (FILE* pf = std::fopen(name.c_str(), "wb")) {
                std::fprintf(pf, "P6\n%u %u\n255\n", w, h);
                std::fwrite(px.data(), 1, px.size(), pf);
                std::fclose(pf);
            }
            return;
        }
        std::fprintf(stderr, "could not read the presented image back\n");
        return;
    }
    const std::uint32_t* src = shown.blanked ? nullptr : frame_pixels();
    if (!src && !shown.blanked)
        return;
    FILE* f = std::fopen(name.c_str(), "wb");
    if (!f)
        return;
    std::fprintf(f, "P6\n%u %u\n255\n", shown.width, shown.height);
    const std::size_t n = static_cast<std::size_t>(shown.width) * shown.height;
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint32_t p = src ? src[i] : 0u;
        const unsigned char rgb[3] = {static_cast<unsigned char>(p),
                                      static_cast<unsigned char>(p >> 8),
                                      static_cast<unsigned char>(p >> 16)};
        std::fwrite(rgb, 1, 3, f);
    }
    std::fclose(f);
}

Live::TextureCounts Live::texture_counts() {
#ifdef DREAM_HAS_SURFACE_RENDERER
    if (surface_)
        return surface_->visit([](auto& device) {
            const auto& api = device.api;
            return TextureCounts{api.decoded, api.failed, api.overwritten};
        });
#endif
#ifdef DREAM_WITH_VULKAN
    const auto& cache = renderer.textures();
    return {cache.decoded, cache.failed, cache.overwritten};
#else
    return {};
#endif
}

void Live::capture(const VideoState& display) {
    char stem[64];
    std::snprintf(stem, sizeof stem, "capture-%03u", captures++);
    screenshot_to(std::string(stem) + ".ppm");
    if (shown_target_ && !shown_target_->stream.empty()) {
        const auto& stream = shown_target_->stream;
        if (FILE* f = std::fopen((std::string(stem) + ".ta").c_str(), "wb")) {
            std::fwrite(stream.data(), sizeof(std::uint32_t), stream.size(), f);
            std::fclose(f);
        }
        if (FILE* f = std::fopen((std::string(stem) + ".ta.sprites").c_str(), "wb")) {
            const auto& tags = shown_target_->sprite_groups;
            if (!tags.empty())
                std::fwrite(tags.data(), sizeof(std::uint32_t), tags.size(), f);
            std::fclose(f);
        }
    }
    if (FILE* f = std::fopen((std::string(stem) + ".vram").c_str(), "wb")) {
        for (const auto& page : *display.pages) std::fwrite(page->data(), 1, page->size(), f);
        std::fclose(f);
    }
    if (FILE* f = std::fopen((std::string(stem) + ".vram.regs").c_str(), "wb")) {
        std::fwrite(display.regs.data(), sizeof(std::uint32_t), display.regs.size(), f);
        std::fclose(f);
    }
    if (FILE* f = std::fopen((std::string(stem) + ".txt").c_str(), "w")) {
        std::fprintf(f, "guest frame %llu, presented frame %llu\n",
                     static_cast<unsigned long long>(guest_frame),
                     static_cast<unsigned long long>(presented));
        std::fprintf(f, "renders %llu, backgrounds %llu, written back %llu\n",
                     static_cast<unsigned long long>(rendered),
                     static_cast<unsigned long long>(backgrounds),
                     static_cast<unsigned long long>(written_back));
        const auto counts = texture_counts();
        std::fprintf(f, "textures: %u decoded, %u failed, %u overwritten\n", counts.decoded,
                     counts.failed, counts.overwritten);
        std::fprintf(f, "display: %s\n", shown.describe().c_str());
        const char* source = shown_target_ ? "the renderer" : "video memory";
        std::fprintf(f, "source: %s\n", shown.blanked ? "video blank" : source);
        std::fprintf(f, "parameter words: %zu\n", shown_target_ ? shown_target_->stream.size() : 0);
        if (shown_target_) {
            const auto& target = *shown_target_;
            const auto& cache = target.sprite_cache;
            const auto tagged =
                std::count_if(target.sprite_groups.begin(), target.sprite_groups.end(),
                              [](std::uint32_t group) { return group != 0; });
            const char* status = "disabled";
            if (target.active_sprite_level != 0)
                status = target.active_sprite_level == target.requested_sprite_level
                             ? "active"
                             : "lower_level_pipeline";
            else if (uses_sprite_tags(target.sprite_filter))
                status = target.requested_sprite_level ? "pipeline_unavailable" : "no_tagged_draws";
            using render::vk::VideoFilter;
            const char* filter_name = "Sprite filter";
            if (target.sprite_filter == VideoFilter::ScaleNxPlus)
                filter_name = "ScaleNxPlus";
            else if (target.sprite_filter == VideoFilter::SpriteXbrzAuto)
                filter_name = "xBRZ";
            else if (target.sprite_filter == VideoFilter::LinearSoftening)
                filter_name = "Linear Softening";
            std::fprintf(f,
                         "%s: %s, render guest frame %llu, requested LV%u, active LV%u, "
                         "%zu tagged packets, %zu filtered quads, %zu fallback quads\n",
                         filter_name, status, static_cast<unsigned long long>(target.guest_frame),
                         target.requested_sprite_level, target.active_sprite_level,
                         static_cast<std::size_t>(tagged), target.filtered_sprite_quads,
                         target.sprite_fallbacks.size());
            if (render::supports_advanced_filters(window.backend()))
                std::fprintf(f,
                             "%s cache: resident LV%u, %zu -> %zu / %zu RGBA bytes, "
                             "%zu / %zu entries, %llu uploads, reset after limit: %s\n",
                             filter_name, cache.level, cache.start_bytes, cache.bytes,
                             cache.byte_limit, cache.entries, cache.entry_limit,
                             static_cast<unsigned long long>(cache.uploads),
                             cache.reset_after_limit ? "yes" : "no");
            for (const auto& fallback : target.sprite_fallbacks) {
                std::fprintf(f,
                             "%s fallback: %s, vertex %u, group %u, TCW 0x%08x, "
                             "requested RGBA bytes %zu\n",
                             filter_name, sprite_fallback_name(fallback.reason),
                             fallback.first_vertex, fallback.group, fallback.tcw,
                             fallback.requested_bytes);
            }
        } else {
            std::fprintf(f, "Sprite filter: no rendered frame for this scanout\n");
        }
        std::fclose(f);
    }
    std::printf("captured %s.{ppm,ta,vram,vram.regs,txt} at guest frame %llu\n", stem,
                static_cast<unsigned long long>(guest_frame));
}

unsigned Live::bytes_per_written_pixel(const dream::render::FramebufferInfo& info) {
    switch (info.format) {
        case dream::render::FramebufferFormat::Rgb888:
            return 3;
        case dream::render::FramebufferFormat::Argb8888:
            return 4;
        default:
            return 2;
    }
}

}  // namespace dream::boot

#endif  // DREAM_WITH_RENDERER
