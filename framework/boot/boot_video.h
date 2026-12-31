#pragma once

#ifdef DREAM_WITH_RENDERER

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "dream/render/display_list.h"
#include "dream/render/framebuffer.h"
#include "dream/render/frontend/device.h"
#include "dream/render/submission.h"
#include "dream/render/ui/overlay.h"
#include "dream/render/video_options.h"
#include "dream/render/window.h"
#include "dream/runtime/maple/maple.h"
#include "dream/runtime/mem/dc_memory.h"

#include "patches/patches.h"
#include "video/ninja_commands.h"
#include "video/video_queue.h"

namespace dream::boot {

static_assert(kRenderTargetCount == render::frontend::kTargetCapacity);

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
    using TextureCounts = render::frontend::TextureCounts;
    struct RenderedTarget {
        std::vector<render::SpriteFallbackDraw> sprite_fallbacks;
        render::SpriteCacheStats sprite_cache;
        std::size_t filtered_sprite_quads = 0;
        unsigned requested_sprite_level = 0;
        unsigned active_sprite_level = 0;
        render::VideoFilter sprite_filter = render::VideoFilter::Original;
        std::vector<std::uint32_t> stream;
#ifdef DREAM_NINJA_LIVE
        std::shared_ptr<const NinjaBatch> source;
#endif
        std::vector<std::uint32_t> sprite_groups;
        std::uint32_t address = 0;
        std::uint64_t last_render = 0;
        std::uint64_t guest_frame = 0;
        std::uint32_t width = 0, height = 0;
    };

    explicit Live(dream::render::Window& host_window, render::RenderProfile profile = {});
    ~Live();

    bool start(unsigned scale_steps, bool validation, const std::string& title,
               const Patches& patches, render::Backend backend = render::kDefaultBackend);
    void update_presentation();
    void set_video_filter(dream::render::VideoFilter filter);
    void select_vram(const std::shared_ptr<const VideoPages>& pages);
    bool render(VideoRender& job);
    SlotData save_frame();
    SlotData reset_for_load(SlotData from_disk);
    void show_slot_notice(SlotNotice notice, unsigned number);
    dream::render::ui::ImGuiOverlay::Actions present(const VideoState& display, unsigned requests,
                                                     bool show_menu = false);
    // UI-only refreshes do not advance the guest FPS counter.
    dream::render::ui::ImGuiOverlay::Actions redraw(bool show_menu, bool dim_background,
                                                    unsigned requests = 0);

    void read_controls(dream::maple::ControllerState& pad1, dream::maple::ControllerState& pad2,
                       bool& coin1, bool& coin2) const;
    void load_arcade_input();
    void save_arcade_input();

    void update_counter(std::uint64_t guest_cycles);
    void screenshot();
    void screenshot_to(const std::string& name);
    void capture(const VideoState& display);
    TextureCounts texture_counts();

    static constexpr auto kGuestWidth = render::frontend::kGuestWidth;
    static constexpr auto kGuestHeight = render::frontend::kGuestHeight;

    dream::render::Window& window;
    dream::render::ui::ImGuiOverlay imgui;
    dream::render::DisplayList decoder;
#ifdef DREAM_NINJA_LIVE
    NinjaFrames ninja;
    bool host_draw = false;
    bool compact_native = false;
    std::atomic<bool> need_tag_stream{false};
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
    const render::SpriteLayout* sprite_layout = nullptr;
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
    const render::RenderProfile profile_;
    render::PresentationOptions presentation_{};
    std::array<RenderedTarget, kRenderTargetCount> targets_;
    RenderedTarget* shown_target_ = nullptr;
    // Normal play renders directly to GPU targets, without updating the CPU
    // framebuffer. One independent image keeps a paused restore visible.
    SlotData saved_;
    bool showing_saved_ = false;
    const char* notice_key_ = nullptr;
    unsigned notice_slot_ = 0;
    std::chrono::steady_clock::time_point notice_until_{};
    std::unique_ptr<render::frontend::Device> device_;
    bool report_render_error();
    render::VideoFilter video_filter_ = render::VideoFilter::Original;
};

}  // namespace dream::boot

#endif  // DREAM_WITH_RENDERER
