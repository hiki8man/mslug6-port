#pragma once

#ifdef DREAM_WITH_RENDERER

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <variant>
#include <vector>

#include "dream/render/display_list.h"
#include "dream/render/framebuffer.h"
#include "dream/render/vk/imgui_overlay.h"
#include "dream/render/vk/window.h"
#include "dream/runtime/maple/maple.h"
#include "dream/runtime/mem/dc_memory.h"

#include "runtime/boot/patches/patches.h"

#ifdef DREAM_WITH_DX11
#include "dream/render/dx11/renderer.h"
#elif defined(DREAM_WITH_DX9)
#include "dream/render/dx9/renderer.h"
#elif defined(DREAM_WITH_OPENGL)
#include "dream/render/gl/renderer.h"
#else
#include "dream/render/vk/offscreen.h"
#include "dream/render/vk/present.h"
#include "dream/render/vk/renderer.h"
#endif

namespace dream::boot {

#if defined(DREAM_WITH_DX11)
namespace renderer_backend = render::dx11;
#elif defined(DREAM_WITH_DX9)
namespace renderer_backend = render::dx9;
#elif defined(DREAM_WITH_OPENGL)
namespace renderer_backend = render::gl;
#endif

constexpr unsigned kVideoPageSize = 4096;
constexpr std::size_t kRenderTargetCount = 8;
#ifdef DREAM_WITH_VULKAN
static_assert(kRenderTargetCount <= render::vk::Presenter::kMaxExternalViews);
#endif
using VideoPage = std::array<std::uint8_t, kVideoPageSize>;
using VideoPages =
    std::array<std::shared_ptr<const VideoPage>, dream::mem::DcMemory::kVramSize / kVideoPageSize>;

// Published frames own their view of VRAM. Clean pages can be shared even when the consumer
// skips a frame. The dirty bitmap and live VRAM belong to the emulation thread.
class VideoSnapshots {
public:
    std::shared_ptr<const VideoPages> capture(dream::mem::DcMemory& memory);

private:
    std::shared_ptr<const VideoPages> pages_;
};

struct VideoState {
    std::array<std::uint32_t, 0x2000 / sizeof(std::uint32_t)> regs{};
    std::shared_ptr<const VideoPages> pages;
    std::uint64_t frame = 0;
};

struct VideoRender {
    VideoState state;
    std::vector<std::uint32_t> stream;
    std::uint32_t address = 0;
    dream::mem::DcMemory* writeback = nullptr;  // borrowed while the producer waits
    std::shared_ptr<std::promise<bool>> done;
    std::vector<RenderBackgroundPatch> background_patches;
    std::vector<std::uint32_t> sprite_groups;
};

using VideoWork = std::variant<VideoRender, VideoState>;

class VideoQueue {
public:
    enum Request : unsigned { ToggleFps = 1, Screenshot = 2, Capture = 4 };
    enum class TakeStatus { Work, Timeout, Closed };

    bool enqueue(VideoRender draw);
    void scan_out(VideoState display);
    TakeStatus take_or_timeout(VideoWork& work, int timeout_ms);
    void notify();
    bool take(VideoWork& work);
    void close(bool discard = false);

    void publish_input(const dream::maple::ControllerState& pad1,
                       const dream::maple::ControllerState& pad2, bool coin1, bool coin2);
    dream::maple::ControllerState read_input(dream::maple::ControllerState& pad2, bool& coin1,
                                             bool& coin2);

    std::uint64_t skipped_renders = 0;
    std::uint64_t skipped_presents = 0;
    std::atomic<std::uint64_t> guest_cycles{0};
    std::atomic<unsigned> requests{0};

private:
    std::mutex mutex_;
    std::mutex input_mutex_;
    std::condition_variable ready_;
    std::deque<VideoWork> jobs_;
    bool closed_ = false;
    dream::maple::ControllerState input_{};
    dream::maple::ControllerState input_p2_{};
    std::uint16_t pressed_ = 0;
    std::uint16_t pressed_p2_ = 0;
    bool coin_ = false;
    bool coin_pressed_ = false;
    bool coin_p2_ = false;
    bool coin_p2_pressed_ = false;
};

struct VideoStress {
    enum class Point { None, Baseline, Offscreen, Present, Logic };
    Point point = Point::None;
    std::uint64_t first = 4500;
    std::uint64_t last = 5100;
    std::chrono::milliseconds delay{100};
    std::uint64_t stalls = 0;

    VideoStress();
    void stall(Point stage, std::uint64_t frame);
};

struct Live {
    struct TextureCounts {
        std::uint32_t decoded, failed, overwritten;
    };

    struct RenderedTarget {
#ifndef DREAM_WITH_VULKAN
        renderer_backend::Target backend_image;
#else
        std::unique_ptr<dream::render::vk::Offscreen> image;
        std::vector<dream::render::vk::Renderer::SpriteFallbackDraw> sprite_fallbacks;
        dream::render::vk::TextureCache::SpriteCacheStats sprite_cache;
        std::size_t filtered_sprite_quads = 0;
        unsigned requested_sprite_level = 0;
        unsigned active_sprite_level = 0;
        render::vk::VideoFilter sprite_filter = render::vk::VideoFilter::Original;
#endif
        std::vector<std::uint32_t> stream;
        std::vector<std::uint32_t> sprite_groups;
        std::uint32_t address = 0;
        std::uint64_t last_render = 0;
        std::uint64_t guest_frame = 0;
        std::uint32_t width() const;
        std::uint32_t height() const;
    };

    explicit Live(dream::render::vk::Window& host_window);
    ~Live();

    bool start(unsigned scale_steps, bool validation, const std::string& title,
               const Patches& patches);
    void set_crop_448p(bool enabled);
    void set_video_filter(dream::render::vk::VideoFilter filter);
    void select_vram(const std::shared_ptr<const VideoPages>& pages);
    bool render(VideoRender& job);
    dream::render::vk::ImGuiOverlay::Actions present(const VideoState& display,
                                                     std::uint64_t guest_cycles, unsigned requests,
                                                     bool show_menu = false);
    dream::render::vk::ImGuiOverlay::Actions present_paused(bool show_menu, unsigned requests);

    void read_controls(dream::maple::ControllerState& pad1, dream::maple::ControllerState& pad2,
                       bool& coin1, bool& coin2) const;
    void load_arcade_input();
    void save_arcade_input();

    void update_counter(std::uint64_t guest_cycles);
    void screenshot();
    void screenshot_to(const std::string& name);
    void capture(const VideoState& display);
    TextureCounts texture_counts();

    static constexpr std::uint32_t kGuestWidth = 640;
    static constexpr std::uint32_t kGuestHeight = 480;

    dream::render::vk::Window& window;
#ifdef DREAM_WITH_VULKAN
    dream::render::vk::Renderer renderer;
    dream::render::vk::Presenter presenter;
#endif
    dream::render::vk::ImGuiOverlay imgui;
    dream::render::DisplayList decoder;
#ifdef DREAM_WITH_VULKAN
    dream::render::vk::FrameGeometry geometry;
#endif
    dream::render::FramebufferInfo shown;
    std::vector<std::uint32_t> pixels;
    std::string error;
    std::uint64_t rendered = 0, written_back = 0, presented = 0, palette_changes = 0,
                  decoded_frames = 0, backgrounds = 0, texture_renders = 0;
    std::uint64_t guest_frame = 0;
    VideoStress stress;
    unsigned screenshots = 0, captures = 0;
    bool show_fps = true;
    bool crop_448p = false;
    void (*enable_sprite_tags)(bool) = nullptr;
    std::string bindings_path;
    std::uint64_t screenshot_at = 0, capture_at = 0;
    std::uint64_t screenshot_every = 0, screenshot_next = 0;
    std::chrono::steady_clock::time_point fps_mark{};
    std::uint64_t fps_frames_at_mark = 0;
    double fps_guest_at_mark = 0;
    double fps_shown = 0, speed_shown = 0;
    bool shot_presented = false;
    bool have_frame = false, reported_error = false;

private:
#ifdef DREAM_WITH_VULKAN
    bool report_render_error(const dream::render::vk::Offscreen& image);
#endif
    RenderedTarget* rendered_target(std::uint32_t address);
    RenderedTarget& target_for_write(std::uint32_t address, std::uint32_t scanout);
    const std::uint32_t* frame_pixels();
    void write_back(const dream::render::FramebufferInfo& target, const std::uint32_t* pixels,
                    std::uint32_t width, std::uint32_t height, dream::mem::DcMemory& memory,
                    bool to_texture);
    void invalidate_textures(std::uint32_t begin, std::uint32_t end);
    std::optional<render::vk::ImGuiOverlay::Actions> draw_window(bool show_menu, bool paused,
                                                                 bool capture_presented);
    static unsigned bytes_per_written_pixel(const dream::render::FramebufferInfo& info);

    std::vector<std::uint8_t> vram_ = std::vector<std::uint8_t>(dream::mem::DcMemory::kVramSize);
    std::shared_ptr<const VideoPages> vram_pages_;
    unsigned pending_requests_ = 0;
    unsigned fixed_scale_steps_ = 0;
    bool force_full_height_ = false;
    std::array<RenderedTarget, kRenderTargetCount> targets_;
    RenderedTarget* shown_target_ = nullptr;
#ifndef DREAM_WITH_VULKAN
    bool render_backend(VideoRender& job, render::Frame& frame,
                        const render::FramebufferInfo& target, RenderedTarget* slot,
                        bool valid_target, bool to_texture,
                        const std::function<void()>& textures_ready);
    renderer_backend::Renderer backend_;
    renderer_backend::Target backend_scratch_;
    std::vector<std::uint32_t> backend_readback_;
#else
    dream::render::vk::VideoFilter video_filter_ = dream::render::vk::VideoFilter::Original;
    dream::render::vk::Offscreen scratch_;
    dream::render::vk::Offscreen* last_draw_ = nullptr;
#endif
};

}  // namespace dream::boot

#endif  // DREAM_WITH_RENDERER
