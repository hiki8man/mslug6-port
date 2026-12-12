// SDL3 window and input. The Vulkan build also owns its window swapchain here.
#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "dream/render/backend.h"
#include "dream/render/input.h"
#include "dream/render/vk/arcade_input.h"
#ifdef DREAM_WITH_VULKAN
#include "dream/render/vk/context.h"
#include "dream/render/vk/resources.h"

#include <vulkan/vulkan.h>
#endif

struct SDL_Window;
struct SDL_Gamepad;

namespace dream::render::vk {

// The controls a Dreamcast pad offers, as the window sees them. SDL's key codes stop here: the
// launcher maps these onto the Maple controller, so the keyboard layout lives in one place and the
// runtime never learns what a keyboard is.
//
//   arrow keys   d-pad          Z X A S   the A, B, X and Y buttons
//   return       start          Q W       the left and right analogue triggers
//   F12          screenshot     F11       capture everything about this frame
//   F1           the binding screen
//   escape       quit, or back while the binding screen is up
//
// These are the launcher's own keys and are deliberately not bindable. Menu and Back in particular
// are the way out of a layout that no longer works, so they cannot be rebound away.
enum class Control : unsigned {
    Up,
    Down,
    Left,
    Right,
    A,
    B,
    X,
    Y,
    Start,
    LeftTrigger,
    RightTrigger,
    Screenshot,
    Capture,
    ToggleFps,
    Menu,
    Back,
    Coin,  // cart titles: the board's coin switch (fixed to 5, like the arcade panel)
    Count
};

class Window {
public:
    Window() = default;
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    // How finished frames reach the display. FIFO is vsync and is the only mode Vulkan guarantees,
    // so it is the default and the fallback.
    enum class PresentMode { Fifo, Mailbox, Immediate };
    // Call before create(). A mode the surface does not offer falls back to FIFO rather than
    // failing: a benchmark flag should not be able to stop the window opening.
    void set_present_mode(PresentMode m) noexcept { wanted_present_ = m; }
    PresentMode present_mode() const noexcept { return wanted_present_; }

    // Opens the window and creates the context, surface and swapchain. False on failure with
    // error() set; a machine with no display is an ordinary failure, not an exception.
    bool create(const char* title, int width, int height, bool want_validation,
                float aspect_ratio = 0.0f, Backend backend = kDefaultBackend);
    Backend backend() const noexcept { return backend_; }
    // Queue an aspect-ratio change for the SDL event thread.
    void set_aspect_ratio(std::uint32_t guest_w, std::uint32_t guest_h);
    void destroy();

#ifdef DREAM_WITH_VULKAN
    // Acquires the next image. Returns false when the swapchain needs rebuilding (a resize), in
    // which case the caller should call recreate_swapchain() and try again.
    bool begin_frame(std::uint32_t& image_index, VkCommandBuffer& cmd);
    enum class FrameStatus { Ready, Busy, Recreate };
    FrameStatus begin_frame(std::uint32_t& image_index, VkCommandBuffer& cmd,
                            std::uint64_t timeout_ns);
    bool end_frame(std::uint32_t image_index);
    bool recreate_swapchain();
#endif

    // True while the user has not closed the window; pumps the event queue and refreshes the
    // control state below.
    bool poll();

    // Held down as of the last poll().
    bool held(Control c) const noexcept;
    // Went down since the previous poll(): for controls that act once rather than hold.
    bool pressed(Control c) const noexcept;

    // Escape closes the window by default. The binding screen turns that off while it is up, so
    // that backing out of a capture is not also the end of the run; Control::Back still reports
    // the press either way.
    void set_escape_quits(bool yes) noexcept { escape_quits_ = yes; }

    // --- the guest pad, through the player's bindings ------------------------------------------
    //
    // Control above is the launcher's own fixed keys (screenshot, capture, the menu). PadControl is
    // what the player binds, and the two are separate so that rebinding the game's buttons can
    // never take the menu key away and leave no way back.

    // Resolves the portable names in `b` to SDL codes once, here, rather than per frame.
    void set_bindings(const Bindings& b);
    const Bindings& bindings() const noexcept { return bindings_; }

    // Multi-binding P1 / P2 / System arcade map (PPSSPP-style).
    void set_arcade_input(const ArcadeInputMap& map);
    const ArcadeInputMap& arcade_input() const noexcept { return arcade_map_; }
    bool arcade_held(ArcadeAction a) const noexcept;
    bool arcade_pressed(ArcadeAction a) const noexcept;

    bool pad_held(PadControl c) const noexcept;
    bool pad_pressed(PadControl c) const noexcept;
    // 0 to 1. A digital source reads 1 while held, except that a trigger with the ramp enabled
    // rises over about 150 ms, because a keyboard accelerator that is only ever fully down or
    // fully up is most of why a driving game needs a pad.
    float pad_value(PadControl c) const noexcept;

    // "KEYBOARD" first, then one row per connected pad. Rebuilt on hot-plug.
    const std::vector<std::string>& devices() const noexcept { return devices_; }
    bool gamepad_connected() const noexcept { return !pads_.empty(); }

    // Rebinding: the next physical input becomes a Binding rather than reaching the game. Escape
    // cancels. While capturing, pad_held() reports nothing, so the key being bound cannot also be
    // played.
    void begin_capture() noexcept;
    void cancel_capture() noexcept;
    bool capturing() const noexcept { return capturing_; }
    // True once, on the poll that captured something. `cancelled` distinguishes escape from a
    // binding, because those mean different things to the caller.
    bool take_capture(Binding& out, bool& cancelled) noexcept;

#ifdef DREAM_WITH_VULKAN
    // Copies the last presented image into `out` as 8-bit RGB rows, top to bottom. For
    // screenshots and for tests that want to look at what was drawn.
    bool read_pixels(std::vector<std::uint8_t>& out, std::uint32_t& width, std::uint32_t& height);

    Context& context() noexcept { return ctx_; }
#endif
#ifdef DREAM_WITH_VULKAN
    std::uint32_t image_count() const noexcept {
        return static_cast<std::uint32_t>(images_.size());
    }
    VkRenderPass render_pass() const noexcept { return render_pass_; }
    VkFramebuffer framebuffer(std::uint32_t i) const noexcept { return framebuffers_[i]; }
    VkExtent2D extent() const noexcept { return extent_; }
#endif
    SDL_Window* sdl_window() const noexcept { return window_; }
    struct DrawableExtent {
        std::uint32_t width, height;
    };
    DrawableExtent drawable_extent() const noexcept {
        const auto size = drawable_size_.load();
        return {static_cast<std::uint32_t>(size >> 32), static_cast<std::uint32_t>(size)};
    }
    const std::string& error() const noexcept { return error_; }

    // Optional hook receiving every raw SDL_Event (passed as const SDL_Event*) on the poll thread.
    void set_event_callback(void (*fn)(const void* sdl_event, void* user), void* user) noexcept {
        event_cb_ = fn;
        event_cb_user_ = user;
    }

private:
    void apply_window_aspect();

    SDL_Window* window_ = nullptr;
    Backend backend_ = kDefaultBackend;
    bool video_initialized_ = false, gamepads_initialized_ = false;
#ifdef DREAM_WITH_VULKAN
    bool create_swapchain();
    void destroy_swapchain();
    VkPresentModeKHR choose_present_mode() const;
    std::uint64_t swapchain_size_ = 0;
    Context ctx_;
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D extent_{};
    std::vector<VkImage> images_;
    std::vector<VkImageView> views_;
    std::vector<VkFramebuffer> framebuffers_;
    VkRenderPass render_pass_ = VK_NULL_HANDLE;
    AttachmentImage depth_;
    VkFormat depth_format_ = VK_FORMAT_UNDEFINED;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> cmds_;
    std::vector<VkFence> fences_;
    std::vector<VkSemaphore> acquired_, rendered_;
    std::uint32_t frame_ = 0;
    std::uint32_t last_presented_ = 0;
#endif
    bool held_[static_cast<unsigned>(Control::Count)]{};
    bool pressed_[static_cast<unsigned>(Control::Count)]{};
    bool running_ = true;
    // SDL publishes drawable size on the event thread. The Vulkan owner keeps its own copy.
    std::atomic<std::uint64_t> drawable_size_{0};
    std::atomic<std::uint64_t> requested_aspect_{0};
    std::uint64_t applied_aspect_ = 0;
    std::string error_;

    // One binding resolved to the codes SDL actually compares against.
    struct Resolved {
        BindSource source = BindSource::None;
        int code = 0;
        int sign = 1;
    };
    Bindings bindings_;
    Resolved key_[kPadControlCount]{};
    Resolved gpad_[kPadControlCount]{};
    ArcadeInputMap arcade_map_ = ArcadeInputMap::defaults();
    std::array<std::vector<Resolved>, kArcadeActionCount> arcade_resolved_{};
    struct ResolvedCombo {
        Resolved kbd{};
        Resolved pad{};
        std::uint8_t mask = 0;
    };
    std::array<std::array<ResolvedCombo, kComboSlotCount>, 2> combo_resolved_{};
    bool arcade_held_[kArcadeActionCount]{};
    bool arcade_pressed_[kArcadeActionCount]{};
    bool pad_held_[kPadControlCount]{};
    bool pad_pressed_[kPadControlCount]{};
    float pad_value_[kPadControlCount]{};
    // How long each trigger has been held, for the ramp. In poll ticks rather than seconds, scaled
    // by the measured frame interval, so a fast host does not ramp faster than a slow one.
    float ramp_[kPadControlCount]{};
    std::uint64_t last_poll_ns_ = 0;

    std::vector<SDL_Gamepad*> pads_;
    std::vector<std::string> devices_;
    void refresh_devices();

    bool capturing_ = false, captured_ = false, capture_cancelled_ = false;
    bool escape_quits_ = true;
    PresentMode wanted_present_ = PresentMode::Fifo;
    Binding capture_{};
    void (*event_cb_)(const void*, void*) = nullptr;
    void* event_cb_user_ = nullptr;
};

// Where a player's bindings are kept when nothing else is asked for: the host's own per-user
// settings directory, so one layout follows them across every title rather than being written
// beside whichever game happened to be running. Empty when SDL cannot name such a place, which the
// caller should treat as "do not persist" rather than as a failure.
std::string default_bindings_path();

}  // namespace dream::render::vk
