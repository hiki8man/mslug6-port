// See window.h.
#include "dream/render/vk/window.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <SDL3/SDL.h>
#ifdef DREAM_WITH_VULKAN
#include <SDL3/SDL_vulkan.h>
#endif

namespace dream::render::vk {

namespace {
#ifdef DREAM_WITH_VULKAN
constexpr std::uint32_t kFramesInFlight = 2;
#endif

std::uint64_t pack_size(int width, int height) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(width)) << 32) |
           static_cast<std::uint32_t>(height);
}

// The keyboard layout, in Control order. Scancodes rather than key codes, so the physical key is
// the same wherever the layout puts the letter on it.
constexpr SDL_Scancode kScancodes[static_cast<unsigned>(Control::Count)] = {
    SDL_SCANCODE_UP,     SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT,
    SDL_SCANCODE_Z,      SDL_SCANCODE_X,    SDL_SCANCODE_A,    SDL_SCANCODE_S,
    SDL_SCANCODE_RETURN, SDL_SCANCODE_Q,    SDL_SCANCODE_W,    SDL_SCANCODE_F12,
    SDL_SCANCODE_F11,    SDL_SCANCODE_F10,  SDL_SCANCODE_TAB,  SDL_SCANCODE_ESCAPE,
    SDL_SCANCODE_5,
};

// The same controls on a pad, so somebody rebinding a pad does not have to reach for the keyboard
// to do it. Fixed like the keys above and for the same reason: these are the way out of a layout
// that no longer works. Back (select) opens the screen, south confirms, east goes back -- SDL's
// positional names, so the physical button is the same whatever the face labels say. INVALID means
// the control is keyboard-only: a screenshot is not something to hit by accident mid-race.
constexpr SDL_GamepadButton kNavButtons[static_cast<unsigned>(Control::Count)] = {
    SDL_GAMEPAD_BUTTON_DPAD_UP,    SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT,
    SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_SOUTH,     SDL_GAMEPAD_BUTTON_EAST,
    SDL_GAMEPAD_BUTTON_INVALID,    SDL_GAMEPAD_BUTTON_INVALID,   SDL_GAMEPAD_BUTTON_START,
    SDL_GAMEPAD_BUTTON_INVALID,    SDL_GAMEPAD_BUTTON_INVALID,   SDL_GAMEPAD_BUTTON_INVALID,
    SDL_GAMEPAD_BUTTON_INVALID,    SDL_GAMEPAD_BUTTON_INVALID,   SDL_GAMEPAD_BUTTON_BACK,
    SDL_GAMEPAD_BUTTON_EAST,       SDL_GAMEPAD_BUTTON_INVALID,
};
}  // namespace

Window::~Window() {
    destroy();
}

bool Window::create(const char* title, int width, int height, bool want_validation,
                    float aspect_ratio, Backend backend) {
    // Gamepads are optional: a machine with none, or an SDL built without the subsystem, still
    // gets a window and a keyboard. Failing the whole launch over a missing joystick driver would
    // be a poor trade.
    backend_ = backend;
    error_.clear();
    gamepads_initialized_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    if (!gamepads_initialized_)
        SDL_ClearError();
    video_initialized_ = SDL_InitSubSystem(SDL_INIT_VIDEO);
    if (!video_initialized_) {
        error_ = std::string("SDL_Init: ") + SDL_GetError();
        return false;
    }
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE;
#ifdef DREAM_WITH_OPENGL
    if (backend_ == Backend::OpenGL) {
        if (!SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3) ||
            !SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3) ||
            !SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE) ||
            !SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1)) {
            error_ = std::string("SDL_GL_SetAttribute: ") + SDL_GetError();
            return false;
        }
        flags |= SDL_WINDOW_OPENGL;
    }
#endif
#ifdef DREAM_WITH_VULKAN
    if (backend_ == Backend::Vulkan)
        flags |= SDL_WINDOW_VULKAN;
#else
    (void)want_validation;
#endif
    window_ = SDL_CreateWindow(title, width, height, flags);
    if (!window_) {
        error_ = std::string("SDL_CreateWindow: ") + SDL_GetError();
        return false;
    }
    if (aspect_ratio > 0.0f && !SDL_SetWindowAspectRatio(window_, aspect_ratio, aspect_ratio))
        std::fprintf(stderr, "SDL_SetWindowAspectRatio: %s\n", SDL_GetError());
    SDL_GetWindowSizeInPixels(window_, &width, &height);
    drawable_size_.store(pack_size(width, height));
    // Default input bindings also apply to windows using another graphics API.
    refresh_devices();
    set_bindings(Bindings::defaults());
    set_arcade_input(ArcadeInputMap::defaults());
#ifdef DREAM_WITH_VULKAN
    if (backend_ != Backend::Vulkan)
        return true;
    std::uint32_t ext_count = 0;
    const char* const* sdl_exts = SDL_Vulkan_GetInstanceExtensions(&ext_count);
    if (!sdl_exts || !ext_count) {
        error_ = std::string("SDL_Vulkan_GetInstanceExtensions: ") + SDL_GetError();
        return false;
    }
    std::vector<const char*> extensions(sdl_exts, sdl_exts + ext_count);
    if (!ctx_.create(extensions, want_validation)) {
        error_ = ctx_.error();
        return false;
    }

    if (!SDL_Vulkan_CreateSurface(window_, ctx_.instance(), nullptr, &surface_)) {
        error_ = std::string("SDL_Vulkan_CreateSurface: ") + SDL_GetError();
        return false;
    }
    VkBool32 supported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(ctx_.physical_device(), ctx_.queue_family(), surface_,
                                         &supported);
    if (!supported) {
        error_ = "the graphics queue cannot present to this surface";
        return false;
    }

    VkCommandPoolCreateInfo pci{};
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = ctx_.queue_family();
    if (vkCreateCommandPool(ctx_.device(), &pci, nullptr, &pool_) != VK_SUCCESS) {
        error_ = "vkCreateCommandPool failed";
        return false;
    }

    cmds_.resize(kFramesInFlight);
    VkCommandBufferAllocateInfo cai{};
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = pool_;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = kFramesInFlight;
    if (vkAllocateCommandBuffers(ctx_.device(), &cai, cmds_.data()) != VK_SUCCESS) {
        error_ = "vkAllocateCommandBuffers failed";
        return false;
    }

    fences_.resize(kFramesInFlight);
    acquired_.resize(kFramesInFlight);
    rendered_.resize(kFramesInFlight);
    for (std::uint32_t i = 0; i < kFramesInFlight; ++i) {
        VkFenceCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VkSemaphoreCreateInfo sci{};
        sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (vkCreateFence(ctx_.device(), &fci, nullptr, &fences_[i]) != VK_SUCCESS ||
            vkCreateSemaphore(ctx_.device(), &sci, nullptr, &acquired_[i]) != VK_SUCCESS ||
            vkCreateSemaphore(ctx_.device(), &sci, nullptr, &rendered_[i]) != VK_SUCCESS) {
            error_ = "could not create Vulkan frame synchronization";
            return false;
        }
    }
    return create_swapchain();
#else
    return true;
#endif
}

void Window::set_aspect_ratio(std::uint32_t guest_w, std::uint32_t guest_h) {
    if (guest_w != 0 && guest_h != 0)
        requested_aspect_.store((std::uint64_t{guest_w} << 32) | guest_h);
}

void Window::apply_window_aspect() {
    const auto requested = requested_aspect_.load();
    if (!window_ || requested == applied_aspect_)
        return;
    // Let SDL keep the windowed size while maximized, minimized or fullscreen.
    if (SDL_GetWindowFlags(window_) &
        (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED))
        return;

    int width = 0;
    if (!SDL_GetWindowSize(window_, &width, nullptr) || width <= 0)
        return;
    const auto guest_w = static_cast<std::uint32_t>(requested >> 32);
    const auto guest_h = static_cast<std::uint32_t>(requested);
    const float aspect = static_cast<float>(guest_w) / static_cast<float>(guest_h);
    const int height =
        static_cast<int>(std::lround(static_cast<double>(width) * guest_h / guest_w));

    // SDL may resize the window when setting the constraint. Use the width from before that call.
    if (!SDL_SetWindowAspectRatio(window_, aspect, aspect))
        std::fprintf(stderr, "SDL_SetWindowAspectRatio: %s\n", SDL_GetError());
    if (height > 0)
        SDL_SetWindowSize(window_, width, height);
    applied_aspect_ = requested;
}

#ifdef DREAM_WITH_VULKAN
// FIFO is the only mode the specification requires a surface to support, so everything else is
// asked for and accepted only if the surface offers it. Silently falling back is deliberate: this
// is reached from a measurement flag, and a benchmark option that can refuse to open a window is
// worse than one that quietly measures the default.
VkPresentModeKHR Window::choose_present_mode() const {
    if (wanted_present_ == PresentMode::Fifo)
        return VK_PRESENT_MODE_FIFO_KHR;
    const VkPresentModeKHR want = wanted_present_ == PresentMode::Mailbox
                                      ? VK_PRESENT_MODE_MAILBOX_KHR
                                      : VK_PRESENT_MODE_IMMEDIATE_KHR;
    std::uint32_t count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(ctx_.physical_device(), surface_, &count, nullptr);
    std::vector<VkPresentModeKHR> modes(count);
    if (count)
        vkGetPhysicalDeviceSurfacePresentModesKHR(ctx_.physical_device(), surface_, &count,
                                                  modes.data());
    for (VkPresentModeKHR m : modes)
        if (m == want)
            return want;
    std::fprintf(stderr, "present mode not available on this surface; using vsync\n");
    return VK_PRESENT_MODE_FIFO_KHR;
}

bool Window::create_swapchain() {
    swapchain_size_ = drawable_size_.load();
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx_.physical_device(), surface_, &caps);

    std::uint32_t format_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.physical_device(), surface_, &format_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(format_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(ctx_.physical_device(), surface_, &format_count,
                                         formats.data());
    if (formats.empty()) {
        error_ = "Vulkan surface has no supported formats";
        return false;
    }
    VkSurfaceFormatKHR chosen = formats[0];
    for (const auto& f : formats)
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            chosen = f;
    format_ = chosen.format;

    extent_ = caps.currentExtent;
    if (extent_.width == 0xFFFFFFFFu) {
        const auto w = static_cast<std::uint32_t>(swapchain_size_ >> 32);
        const auto h = static_cast<std::uint32_t>(swapchain_size_);
        if (!w || !h)
            return true;
        extent_.width = std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent_.height = std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    if (extent_.width == 0 || extent_.height == 0)
        return true;  // minimised: nothing to build yet

    std::uint32_t image_count = caps.minImageCount + 1;
    if (caps.maxImageCount != 0)
        image_count = std::min(image_count, caps.maxImageCount);

    VkSwapchainCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = surface_;
    sci.minImageCount = image_count;
    sci.imageFormat = format_;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent = extent_;
    sci.imageArrayLayers = 1;
    // TRANSFER_SRC so read_pixels() can copy the presented image out for a screenshot.
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = choose_present_mode();
    sci.clipped = VK_TRUE;
    if (vkCreateSwapchainKHR(ctx_.device(), &sci, nullptr, &swapchain_) != VK_SUCCESS) {
        error_ = "vkCreateSwapchainKHR failed";
        return false;
    }

    std::uint32_t count = 0;
    vkGetSwapchainImagesKHR(ctx_.device(), swapchain_, &count, nullptr);
    images_.resize(count);
    vkGetSwapchainImagesKHR(ctx_.device(), swapchain_, &count, images_.data());

    // Colour and depth. The renderer writes depth from the fragment shader (the hardware's depth
    // is 1/w), so a depth attachment is needed even for opaque geometry.
    depth_format_ = pick_depth_format(ctx_.physical_device());
    if (depth_format_ == VK_FORMAT_UNDEFINED) {
        error_ = "no supported depth format";
        return false;
    }
    if (!depth_.create(ctx_, depth_format_, extent_, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                       VK_IMAGE_ASPECT_DEPTH_BIT)) {
        error_ = "could not create the depth buffer";
        return false;
    }

    VkAttachmentDescription attachments[2]{};
    attachments[0].format = format_;
    attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[0].finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    attachments[1].format = depth_format_;
    attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colour_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &colour_ref;
    subpass.pDepthStencilAttachment = &depth_ref;
    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dep.dstStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    dep.dstAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo rci{};
    rci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    rci.attachmentCount = 2;
    rci.pAttachments = attachments;
    rci.subpassCount = 1;
    rci.pSubpasses = &subpass;
    rci.dependencyCount = 1;
    rci.pDependencies = &dep;
    vkCreateRenderPass(ctx_.device(), &rci, nullptr, &render_pass_);

    views_.resize(count);
    framebuffers_.resize(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        VkImageViewCreateInfo vci{};
        vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vci.image = images_[i];
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = format_;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(ctx_.device(), &vci, nullptr, &views_[i]);
        const VkImageView fb_attachments[2] = {views_[i], depth_.view()};
        VkFramebufferCreateInfo fci{};
        fci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fci.renderPass = render_pass_;
        fci.attachmentCount = 2;
        fci.pAttachments = fb_attachments;
        fci.width = extent_.width;
        fci.height = extent_.height;
        fci.layers = 1;
        vkCreateFramebuffer(ctx_.device(), &fci, nullptr, &framebuffers_[i]);
    }
    return true;
}

void Window::destroy_swapchain() {
    if (!ctx_.device())
        return;
    vkDeviceWaitIdle(ctx_.device());
    for (VkFramebuffer f : framebuffers_) vkDestroyFramebuffer(ctx_.device(), f, nullptr);
    for (VkImageView v : views_) vkDestroyImageView(ctx_.device(), v, nullptr);
    framebuffers_.clear();
    views_.clear();
    images_.clear();
    depth_.destroy();
    if (render_pass_) {
        vkDestroyRenderPass(ctx_.device(), render_pass_, nullptr);
        render_pass_ = VK_NULL_HANDLE;
    }
    if (swapchain_) {
        vkDestroySwapchainKHR(ctx_.device(), swapchain_, nullptr);
        swapchain_ = VK_NULL_HANDLE;
    }
}

bool Window::recreate_swapchain() {
    if (drawable_size_.load() == 0)
        return true;
    destroy_swapchain();
    return create_swapchain();
}

#endif
void Window::refresh_devices() {
    for (SDL_Gamepad* g : pads_)
        if (g)
            SDL_CloseGamepad(g);
    pads_.clear();
    devices_.clear();
    devices_.push_back("KEYBOARD");
    int count = 0;
    if (SDL_JoystickID* ids = SDL_GetGamepads(&count)) {
        for (int i = 0; i < count; ++i) {
            if (SDL_Gamepad* g = SDL_OpenGamepad(ids[i])) {
                pads_.push_back(g);
                const char* name = SDL_GetGamepadName(g);
                devices_.push_back(name && *name ? name : "GAMEPAD");
            }
        }
        SDL_free(ids);
    }
}

void Window::set_bindings(const Bindings& b) {
    bindings_ = b;
    // Names to codes once, here. Doing it per frame would mean a string lookup per control per
    // frame, and would also mean a typo in the file costing performance rather than being noticed.
    auto resolve = [](const DeviceBindings& d, Resolved* out, bool keyboard) {
        for (unsigned i = 0; i < kPadControlCount; ++i) {
            const Binding& bind = d.b[i];
            out[i] = Resolved{};
            if (!bind.bound())
                continue;
            if (keyboard && bind.source == BindSource::Key) {
                const SDL_Scancode sc = SDL_GetScancodeFromName(bind.code.c_str());
                if (sc != SDL_SCANCODE_UNKNOWN)
                    out[i] = Resolved{BindSource::Key, static_cast<int>(sc), 1};
            } else if (!keyboard && bind.source == BindSource::Button) {
                const SDL_GamepadButton bt = SDL_GetGamepadButtonFromString(bind.code.c_str());
                if (bt != SDL_GAMEPAD_BUTTON_INVALID)
                    out[i] = Resolved{BindSource::Button, static_cast<int>(bt), 1};
            } else if (!keyboard && bind.source == BindSource::Axis) {
                const SDL_GamepadAxis ax = SDL_GetGamepadAxisFromString(bind.code.c_str());
                if (ax != SDL_GAMEPAD_AXIS_INVALID)
                    out[i] = Resolved{BindSource::Axis, static_cast<int>(ax), bind.sign};
            }
            // Anything that did not resolve stays unbound: an unknown name must not throw, and
            // must not silently become scancode 0, which is a real key.
        }
    };
    resolve(bindings_.keyboard, key_, true);
    resolve(bindings_.gamepad, gpad_, false);
    SDL_ClearError();
}

void Window::begin_capture() noexcept {
    capturing_ = true;
    captured_ = false;
    capture_cancelled_ = false;
    capture_ = Binding{};
}

void Window::cancel_capture() noexcept {
    capturing_ = false;
    captured_ = false;
}

bool Window::take_capture(Binding& out, bool& cancelled) noexcept {
    if (!captured_)
        return false;
    captured_ = false;
    out = capture_;
    cancelled = capture_cancelled_;
    return true;
}

bool Window::poll() {
    // A capture consumes the physical input that ends it, so the key being bound does not also
    // reach the game on the same frame.
    bool captured_this_poll = false;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (event_cb_)
            event_cb_(&ev, event_cb_user_);
        switch (ev.type) {
            case SDL_EVENT_QUIT:
            case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                running_ = false;
                break;
            case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                if (ev.window.windowID == SDL_GetWindowID(window_))
                    drawable_size_.store(pack_size(ev.window.data1, ev.window.data2));
                break;
            case SDL_EVENT_WINDOW_MINIMIZED:
                if (ev.window.windowID == SDL_GetWindowID(window_))
                    drawable_size_.store(0);
                break;
            case SDL_EVENT_WINDOW_RESTORED:
                if (ev.window.windowID == SDL_GetWindowID(window_)) {
                    int w = 0, h = 0;
                    SDL_GetWindowSizeInPixels(window_, &w, &h);
                    drawable_size_.store(pack_size(w, h));
                }
                break;
            case SDL_EVENT_GAMEPAD_ADDED:
            case SDL_EVENT_GAMEPAD_REMOVED:
                // Hot-plug: rebuild the list and drop every held state. A pad yanked mid-race must
                // release the accelerator rather than leave it held at its last value.
                refresh_devices();
                for (unsigned i = 0; i < kPadControlCount; ++i) {
                    pad_held_[i] = false;
                    pad_pressed_[i] = false;
                    pad_value_[i] = 0.0f;
                    ramp_[i] = 0.0f;
                }
                break;
            case SDL_EVENT_KEY_DOWN:
                if (capturing_ && !captured_this_poll) {
                    captured_this_poll = true;
                    captured_ = true;
                    capturing_ = false;
                    if (ev.key.key == SDLK_ESCAPE) {
                        capture_cancelled_ = true;
                    } else if (const char* n = SDL_GetScancodeName(ev.key.scancode); n && *n) {
                        capture_ = Binding{BindSource::Key, n, 1};
                    } else {
                        capture_cancelled_ = true;
                    }
                } else if (ev.key.key == SDLK_ESCAPE && escape_quits_) {
                    running_ = false;
                }
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                if (capturing_ && !captured_this_poll) {
                    if (const char* n = SDL_GetGamepadStringForButton(
                            static_cast<SDL_GamepadButton>(ev.gbutton.button));
                        n && *n) {
                        captured_this_poll = true;
                        captured_ = true;
                        capturing_ = false;
                        capture_ = Binding{BindSource::Button, n, 1};
                    }
                }
                break;
            case SDL_EVENT_GAMEPAD_AXIS_MOTION:
                // Well past any plausible dead zone, so resting drift never binds an axis by
                // itself while the user is thinking about which button to press.
                if (capturing_ && !captured_this_poll && std::abs(ev.gaxis.value) > 20000) {
                    if (const char* n = SDL_GetGamepadStringForAxis(
                            static_cast<SDL_GamepadAxis>(ev.gaxis.axis));
                        n && *n) {
                        captured_this_poll = true;
                        captured_ = true;
                        capturing_ = false;
                        capture_ = Binding{BindSource::Axis, n, ev.gaxis.value < 0 ? -1 : 1};
                    }
                }
                break;
            default:
                break;
        }
    }

    if (running_)
        apply_window_aspect();

    // Read the whole keyboard rather than tracking key events: a frame wants the state as it is
    // now, and a key pressed and released between two polls should not be missed or repeated.
    const bool* keys = SDL_GetKeyboardState(nullptr);
    for (unsigned i = 0; i < static_cast<unsigned>(Control::Count); ++i) {
        const bool was = held_[i];
        bool now = keys && keys[kScancodes[i]];
        if (kNavButtons[i] != SDL_GAMEPAD_BUTTON_INVALID)
            for (SDL_Gamepad* g : pads_)
                if (g && SDL_GetGamepadButton(g, kNavButtons[i]))
                    now = true;
        held_[i] = now;
        pressed_[i] = now && !was;
    }

    // Seconds since the last poll, for the trigger ramp. Measured rather than assumed, so the ramp
    // takes the same wall time on a fast host as on a slow one.
    const std::uint64_t now_ns = SDL_GetTicksNS();
    float dt = last_poll_ns_ ? static_cast<float>(now_ns - last_poll_ns_) * 1e-9f : 0.0f;
    last_poll_ns_ = now_ns;
    dt = std::clamp(dt, 0.0f, 0.25f);  // a long stall must not jump the ramp to full

    const float dead = static_cast<float>(bindings_.deadzone_percent) / 100.0f;
    for (unsigned i = 0; i < kPadControlCount; ++i) {
        // Digital and analogue sources are gathered separately, because only a digital one ramps.
        // A pad's real trigger position must pass straight through, or a pad would feel worse than
        // the keyboard it is replacing.
        bool digital_on = false;
        float analogue = 0.0f;
        // While capturing, the game gets nothing: a key held down to bind it must not also drive.
        if (!capturing_) {
            if (keys && key_[i].source == BindSource::Key && keys[key_[i].code])
                digital_on = true;
            for (SDL_Gamepad* g : pads_) {
                if (!g)
                    continue;
                if (gpad_[i].source == BindSource::Button) {
                    if (SDL_GetGamepadButton(g, static_cast<SDL_GamepadButton>(gpad_[i].code)))
                        digital_on = true;
                } else if (gpad_[i].source == BindSource::Axis) {
                    const float raw = static_cast<float>(SDL_GetGamepadAxis(
                                          g, static_cast<SDL_GamepadAxis>(gpad_[i].code))) /
                                      32767.0f;
                    // Only the bound half counts, so left and right are separate bindings on one
                    // stick.
                    const float half = gpad_[i].sign < 0 ? -raw : raw;
                    if (half > dead) {
                        // Rescaled from the dead zone's edge rather than from zero, or the stick
                        // would jump to `dead` the instant it left the centre.
                        analogue =
                            std::max(analogue, std::min(1.0f, (half - dead) / (1.0f - dead)));
                    }
                }
            }
        }

        const bool is_trigger = i == static_cast<unsigned>(PadControl::LeftTrigger) ||
                                i == static_cast<unsigned>(PadControl::RightTrigger);
        float value = analogue;
        if (is_trigger && bindings_.trigger_ramp) {
            constexpr float kRampSeconds = 0.15f;
            ramp_[i] = digital_on ? std::min(1.0f, ramp_[i] + dt / kRampSeconds) : 0.0f;
            value = std::max(value, ramp_[i]);
        } else {
            ramp_[i] = 0.0f;
            if (digital_on)
                value = 1.0f;
        }

        const bool was = pad_held_[i];
        pad_held_[i] = value > 0.0f;
        pad_pressed_[i] = pad_held_[i] && !was;
        pad_value_[i] = value;
    }

    // Evaluate multi-binding P1 / P2 / System arcade map.
    auto resolved_active = [&](const Resolved& r, std::size_t pad_idx) -> bool {
        if (r.source == BindSource::Key)
            return keys && keys[r.code];
        if ((r.source == BindSource::Button || r.source == BindSource::Axis) &&
            pad_idx < pads_.size() && pads_[pad_idx]) {
            SDL_Gamepad* g = pads_[pad_idx];
            if (r.source == BindSource::Button)
                return SDL_GetGamepadButton(g, static_cast<SDL_GamepadButton>(r.code));
            const float raw =
                static_cast<float>(SDL_GetGamepadAxis(g, static_cast<SDL_GamepadAxis>(r.code))) /
                32767.0f;
            const float half = r.sign < 0 ? -raw : raw;
            return half > dead;
        }
        return false;
    };

    bool next_arcade[kArcadeActionCount]{};
    if (!capturing_) {
        for (unsigned i = 0; i < kArcadeActionCount; ++i) {
            const auto action = static_cast<ArcadeAction>(i);
            const std::size_t pad_idx = arcade_action_is_p2(action) ? 1u : 0u;
            for (const Resolved& r : arcade_resolved_[i]) {
                if (resolved_active(r, pad_idx)) {
                    next_arcade[i] = true;
                    break;
                }
            }
        }
        // Apply P1/P2 combo slots: holding a combo trigger activates all masked buttons (1..6).
        for (int p = 0; p < 2; ++p) {
            const unsigned btn_base =
                static_cast<unsigned>(p == 0 ? ArcadeAction::P1Btn1 : ArcadeAction::P2Btn1);
            for (unsigned c = 0; c < kComboSlotCount; ++c) {
                const auto& slot = combo_resolved_[p][c];
                if (!slot.mask)
                    continue;
                if (resolved_active(slot.kbd, static_cast<std::size_t>(p)) ||
                    resolved_active(slot.pad, static_cast<std::size_t>(p))) {
                    for (unsigned b = 0; b < 6; ++b) {
                        if (slot.mask & (1u << b))
                            next_arcade[btn_base + b] = true;
                    }
                }
            }
        }
    }
    for (unsigned i = 0; i < kArcadeActionCount; ++i) {
        const bool was = arcade_held_[i];
        arcade_held_[i] = next_arcade[i];
        arcade_pressed_[i] = next_arcade[i] && !was;
    }
    return running_;
}

void Window::set_arcade_input(const ArcadeInputMap& map) {
    arcade_map_ = map;
    auto resolve_one = [](const Binding& b) -> Resolved {
        Resolved r{};
        if (b.source == BindSource::Key) {
            const SDL_Scancode sc = SDL_GetScancodeFromName(b.code.c_str());
            if (sc != SDL_SCANCODE_UNKNOWN) {
                r.source = BindSource::Key;
                r.code = static_cast<int>(sc);
            }
        } else if (b.source == BindSource::Button) {
            const SDL_GamepadButton btn = SDL_GetGamepadButtonFromString(b.code.c_str());
            if (btn != SDL_GAMEPAD_BUTTON_INVALID) {
                r.source = BindSource::Button;
                r.code = static_cast<int>(btn);
            }
        } else if (b.source == BindSource::Axis) {
            const SDL_GamepadAxis ax = SDL_GetGamepadAxisFromString(b.code.c_str());
            if (ax != SDL_GAMEPAD_AXIS_INVALID) {
                r.source = BindSource::Axis;
                r.code = static_cast<int>(ax);
                r.sign = b.sign < 0 ? -1 : 1;
            }
        }
        return r;
    };
    for (unsigned i = 0; i < kArcadeActionCount; ++i) {
        auto& out = arcade_resolved_[i];
        out.clear();
        for (const Binding& b : map.bindings[i]) {
            const Resolved r = resolve_one(b);
            if (r.source != BindSource::None)
                out.push_back(r);
        }
    }
    for (int p = 0; p < 2; ++p) {
        for (unsigned c = 0; c < kComboSlotCount; ++c) {
            combo_resolved_[p][c].kbd = resolve_one(map.combos[p][c].kbd);
            combo_resolved_[p][c].pad = resolve_one(map.combos[p][c].pad);
            combo_resolved_[p][c].mask = map.combos[p][c].mask;
        }
    }
}

bool Window::arcade_held(ArcadeAction a) const noexcept {
    return arcade_held_[static_cast<unsigned>(a)];
}

bool Window::arcade_pressed(ArcadeAction a) const noexcept {
    return arcade_pressed_[static_cast<unsigned>(a)];
}

bool Window::pad_held(PadControl c) const noexcept {
    return pad_held_[static_cast<unsigned>(c)];
}

bool Window::pad_pressed(PadControl c) const noexcept {
    return pad_pressed_[static_cast<unsigned>(c)];
}

float Window::pad_value(PadControl c) const noexcept {
    return pad_value_[static_cast<unsigned>(c)];
}

bool Window::held(Control c) const noexcept {
    return held_[static_cast<unsigned>(c)];
}

bool Window::pressed(Control c) const noexcept {
    return pressed_[static_cast<unsigned>(c)];
}

#ifdef DREAM_WITH_VULKAN
bool Window::begin_frame(std::uint32_t& image_index, VkCommandBuffer& cmd) {
    return begin_frame(image_index, cmd, UINT64_MAX) == FrameStatus::Ready;
}

Window::FrameStatus Window::begin_frame(std::uint32_t& image_index, VkCommandBuffer& cmd,
                                        std::uint64_t timeout_ns) {
    const auto size = drawable_size_.load();
    if (!size)
        return FrameStatus::Busy;
    if (!swapchain_ || size != swapchain_size_)
        return FrameStatus::Recreate;
    const VkResult ready = vkWaitForFences(ctx_.device(), 1, &fences_[frame_], VK_TRUE, timeout_ns);
    if (ready == VK_TIMEOUT)
        return FrameStatus::Busy;
    if (ready != VK_SUCCESS)
        return FrameStatus::Recreate;
    const VkResult r = vkAcquireNextImageKHR(ctx_.device(), swapchain_, timeout_ns,
                                             acquired_[frame_], VK_NULL_HANDLE, &image_index);
    if (r == VK_TIMEOUT || r == VK_NOT_READY)
        return FrameStatus::Busy;
    if (r == VK_ERROR_OUT_OF_DATE_KHR)
        return FrameStatus::Recreate;
    // SUBOPTIMAL still acquires an image and signals the semaphore.
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
        error_ = "vkAcquireNextImageKHR failed";
        return FrameStatus::Recreate;
    }
    vkResetFences(ctx_.device(), 1, &fences_[frame_]);
    cmd = cmds_[frame_];
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    return FrameStatus::Ready;
}

bool Window::end_frame(std::uint32_t image_index) {
    VkCommandBuffer cmd = cmds_[frame_];
    vkEndCommandBuffer(cmd);
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &acquired_[frame_];
    si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &rendered_[frame_];
    vkQueueSubmit(ctx_.queue(), 1, &si, fences_[frame_]);

    VkPresentInfoKHR pi{};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &rendered_[frame_];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &image_index;
    const VkResult r = vkQueuePresentKHR(ctx_.queue(), &pi);
    last_presented_ = image_index;
    frame_ = (frame_ + 1) % kFramesInFlight;
    return r == VK_SUCCESS;
}

bool Window::read_pixels(std::vector<std::uint8_t>& out, std::uint32_t& width,
                         std::uint32_t& height) {
    if (images_.empty())
        return false;
    vkDeviceWaitIdle(ctx_.device());
    width = extent_.width;
    height = extent_.height;
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(width) * height * 4;

    HostBuffer staging;
    if (!staging.ensure(ctx_, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT))
        return false;

    // The image last presented is the one before the frame counter's current slot.
    const std::uint32_t last = (frame_ + kFramesInFlight - 1) % kFramesInFlight;
    VkCommandBuffer cmd = cmds_[last];
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);

    VkImage image = images_[last_presented_];
    VkImageMemoryBarrier to_src{};
    to_src.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_src.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    to_src.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    to_src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_src.image = image;
    to_src.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    to_src.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                         0, nullptr, 0, nullptr, 1, &to_src);

    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {width, height, 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging.handle(), 1,
                           &copy);

    VkImageMemoryBarrier back = to_src;
    back.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    back.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    back.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    back.dstAccessMask = 0;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
                         0, nullptr, 0, nullptr, 1, &back);
    vkEndCommandBuffer(cmd);

    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vkQueueSubmit(ctx_.queue(), 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(ctx_.queue());

    // The swapchain format is BGRA; hand back RGB.
    out.resize(static_cast<std::size_t>(width) * height * 3);
    const auto* src = static_cast<const std::uint8_t*>(staging.mapped());
    if (!src)
        return false;
    for (std::size_t i = 0, n = static_cast<std::size_t>(width) * height; i < n; ++i) {
        out[i * 3 + 0] = src[i * 4 + 2];
        out[i * 3 + 1] = src[i * 4 + 1];
        out[i * 3 + 2] = src[i * 4 + 0];
    }
    return true;
}

#endif
void Window::destroy() {
#ifdef DREAM_WITH_VULKAN
    if (ctx_.device()) {
        vkDeviceWaitIdle(ctx_.device());
        destroy_swapchain();
        for (VkFence f : fences_) vkDestroyFence(ctx_.device(), f, nullptr);
        for (VkSemaphore s : acquired_) vkDestroySemaphore(ctx_.device(), s, nullptr);
        for (VkSemaphore s : rendered_) vkDestroySemaphore(ctx_.device(), s, nullptr);
        cmds_.clear();
        fences_.clear();
        acquired_.clear();
        rendered_.clear();
        if (pool_) {
            vkDestroyCommandPool(ctx_.device(), pool_, nullptr);
            pool_ = VK_NULL_HANDLE;
        }
    }
    if (surface_ && ctx_.instance()) {
        vkDestroySurfaceKHR(ctx_.instance(), surface_, nullptr);
        surface_ = VK_NULL_HANDLE;
    }
    ctx_.destroy();
    frame_ = 0;
    last_presented_ = 0;
    swapchain_size_ = 0;
#endif
    for (SDL_Gamepad* g : pads_)
        if (g)
            SDL_CloseGamepad(g);
    pads_.clear();
    devices_.clear();
    if (window_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    applied_aspect_ = 0;
    requested_aspect_.store(0);
    drawable_size_.store(0);
    running_ = true;
    if (gamepads_initialized_) {
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        gamepads_initialized_ = false;
    }
    if (video_initialized_) {
        // Only stop the subsystems owned by the window. The audio stream can outlive it.
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        video_initialized_ = false;
    }
}

// SDL knows where each host keeps per-user settings, which is the only reason this lives in the
// SDL layer rather than beside the binding model: the model stays free of SDL so it can be tested
// on a runner with no window.
std::string default_bindings_path() {
    char* dir = SDL_GetPrefPath("dream-recomp", "dream-recomp");
    if (!dir)
        return {};
    std::string path = std::string(dir) + "bindings.txt";
    SDL_free(dir);
    return path;
}

bool service_key_held() noexcept {
    const bool* keys = SDL_GetKeyboardState(nullptr);
    return keys && keys[SDL_SCANCODE_F2];
}

bool test_key_held() noexcept {
    const bool* keys = SDL_GetKeyboardState(nullptr);
    return keys && keys[SDL_SCANCODE_F3];
}

void sleep_precise_ns(std::uint64_t ns) noexcept {
    SDL_DelayPrecise(ns);
}

}  // namespace dream::render::vk
