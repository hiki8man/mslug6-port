#pragma once

#ifdef DREAM_WITH_RENDERER

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dream/render/display_list.h"
#include "dream/render/framebuffer.h"
#include "dream/render/sprite_filter.h"
#include "dream/render/ui/overlay.h"
#include "dream/render/video_options.h"
#include "dream/render/window.h"
#include "dream/runtime/maple/maple.h"
#include "dream/runtime/mem/dc_memory.h"

#include "boot/video/video_queue.h"
#include "patches/patches.h"

#ifdef DREAM_WITH_VULKAN
#include "dream/render/vk/offscreen.h"
#include "dream/render/vk/present.h"
#include "dream/render/vk/renderer.h"
#endif

namespace dream::boot {

#ifdef DREAM_WITH_VULKAN
static_assert(kRenderTargetCount <= render::vk::Presenter::kMaxExternalViews);
#endif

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
#ifdef DREAM_WITH_VULKAN
        std::unique_ptr<dream::render::vk::Offscreen> image;
#endif
        std::vector<render::SpriteFallbackDraw> sprite_fallbacks;
        render::SpriteCacheStats sprite_cache;
        std::size_t filtered_sprite_quads = 0;
        unsigned requested_sprite_level = 0;
        unsigned active_sprite_level = 0;
        render::VideoFilter sprite_filter = render::VideoFilter::Original;
        std::vector<std::uint32_t> stream;
        std::vector<std::uint32_t> sprite_groups;
        std::uint32_t address = 0;
        std::uint64_t last_render = 0;
        std::uint64_t guest_frame = 0;
        std::uint32_t width = 0, height = 0;
    };

    explicit Live(dream::render::Window& host_window);
    ~Live();

    bool start(unsigned scale_steps, bool validation, const std::string& title,
               const Patches& patches, render::Backend backend = render::kDefaultBackend);
    void set_crop_448p(bool enabled);
    void set_video_filter(dream::render::VideoFilter filter);
    void select_vram(const std::shared_ptr<const VideoPages>& pages);
    bool render(VideoRender& job);
    dream::render::ui::ImGuiOverlay::Actions present(const VideoState& display,
                                                     std::uint64_t guest_cycles, unsigned requests,
                                                     bool show_menu = false);
    dream::render::ui::ImGuiOverlay::Actions present_paused(bool show_menu, unsigned requests);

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

    dream::render::Window& window;
#ifdef DREAM_WITH_VULKAN
    dream::render::vk::Renderer renderer;
    dream::render::vk::Presenter presenter;
#endif
    dream::render::ui::ImGuiOverlay imgui;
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
    std::optional<render::ui::ImGuiOverlay::Actions> draw_window(bool show_menu, bool paused,
                                                                 bool capture_presented);
    static unsigned bytes_per_written_pixel(const dream::render::FramebufferInfo& info);

    std::vector<std::uint8_t> vram_ = std::vector<std::uint8_t>(dream::mem::DcMemory::kVramSize);
    std::shared_ptr<const VideoPages> vram_pages_;
    unsigned pending_requests_ = 0;
    unsigned fixed_scale_steps_ = 0;
    bool force_full_height_ = false;
    std::array<RenderedTarget, kRenderTargetCount> targets_;
    RenderedTarget* shown_target_ = nullptr;
    // Direct3D and OpenGL share the same window/target path. The device and its targets
    // are allocated together, only for the active backend.
    struct Surface;
    std::unique_ptr<Surface> surface_;
    template <class Device>
    bool render_surface(Device& device, VideoRender& job, render::Frame& frame,
                        const render::FramebufferInfo& target, RenderedTarget* slot,
                        bool valid_target, bool to_texture,
                        const std::function<void()>& textures_ready);
    render::VideoFilter video_filter_ = render::VideoFilter::Original;
#ifdef DREAM_WITH_VULKAN
    dream::render::vk::Offscreen scratch_;
    dream::render::vk::Offscreen* last_draw_ = nullptr;
#endif
};

}  // namespace dream::boot

#endif  // DREAM_WITH_RENDERER
