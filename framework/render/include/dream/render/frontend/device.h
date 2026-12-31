#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "dream/render/fog.h"
#include "dream/render/frontend/draw_plan.h"
#include "dream/render/submission.h"
#include "dream/render/texture.h"
#include "dream/render/ui/overlay.h"
#include "dream/render/window.h"

namespace dream::render::frontend {

inline constexpr std::size_t kTargetCapacity = 8;
using Slot = std::optional<std::size_t>;
using TextureTransform = ::dream::render::TextureTransform;
using PresentResult = std::optional<ui::ImGuiOverlay::Actions>;

struct Scanout {
    Window& window;
    ui::ImGuiOverlay::OverlayState state;
    const std::uint32_t* pixels;
    std::uint32_t width, height;
    PresentationOptions presentation;
    bool smooth;
    bool capture_presented;
};

struct TextureCounts {
    std::uint32_t decoded, failed, overwritten;
};

struct DrawRequest {
    Frame& frame;
    const DrawPlan& plan;
    Slot target;
    float alpha_ref;
    const FogSettings& fog;
    const std::function<void()>& textures_ready;
};

// Borrowed outputs are consumed immediately, before the next device call.
struct DrawResult {
    std::uint32_t width = 0, height = 0;
    const std::uint32_t* pixels = nullptr;
    std::span<const SpriteFallbackDraw> fallbacks;
    SpriteCacheStats cache;
    std::size_t filtered_quads = 0;
    unsigned requested_level = 0, active_level = 0;
    bool filter_failed = false;
};

enum class DrawStatus { Complete, Skipped, Failed };

// Window-thread API. Each device owns its graphics resources and GPU target slots.
// The guest's framebuffer addresses and page snapshots never enter the driver.
class Device {
public:
    virtual ~Device() = default;
    virtual bool start(Window& window, bool validation, std::span<const std::uint8_t> vram,
                       TextureTransform transform) = 0;
    virtual void wait_idle() {}
    virtual bool wait_pending() { return true; }
    virtual PresentationRect extent() const = 0;
    virtual void invalidate(std::uint32_t begin, std::uint32_t end) = 0;
    virtual bool set_palette(const std::uint32_t* palette, PaletteFormat format) = 0;
    virtual std::uint64_t texture_hash(const Polygon& polygon) const = 0;
    virtual TextureCounts texture_counts() = 0;
    virtual DrawStatus draw(const DrawRequest& request, DrawResult& result) = 0;
    virtual PresentResult present(const Scanout& frame, Slot target,
                                  const std::function<void()>& invalidate_targets) = 0;
    virtual const std::uint32_t* readback(std::size_t slot) = 0;
    virtual bool read_presented(std::vector<std::uint8_t>& rgb, std::uint32_t& width,
                                std::uint32_t& height) = 0;
    const std::string& error() const { return error_; }

protected:
    std::string error_;
};

// The caller keeps the menu and the window alive through device destruction.
std::unique_ptr<Device> make_device(Backend backend, ui::ImGuiOverlay& menu,
                                    BatchMode batching = BatchMode::Off);
}  // namespace dream::render::frontend
