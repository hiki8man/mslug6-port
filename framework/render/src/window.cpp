// See window.h.
#include "dream/render/window.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

#include "input/controller_db.h"
#include "window_shortcuts.h"
#include <SDL3/SDL.h>
#ifdef DREAM_WITH_VULKAN
#include "dream/render/vk/swapchain.h"
#endif

namespace dream::render {

namespace {

// Zero means no request. A packed width of zero cannot represent a locked ratio.
constexpr std::uint64_t kFreeAspect = 1;

std::uint64_t pack_size(int width, int height) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(width)) << 32) |
           static_cast<std::uint32_t>(height);
}

// The keyboard layout, in Control order. Scancodes rather than key codes, so the physical key is
// the same wherever the layout puts the letter on it.
constexpr SDL_Scancode kScancodes[static_cast<unsigned>(Control::Count)] = {
    SDL_SCANCODE_UP,      SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT,
    SDL_SCANCODE_Z,       SDL_SCANCODE_X,    SDL_SCANCODE_A,    SDL_SCANCODE_S,
    SDL_SCANCODE_RETURN,  SDL_SCANCODE_Q,    SDL_SCANCODE_W,    SDL_SCANCODE_F12,
    SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_F10,  SDL_SCANCODE_TAB,  SDL_SCANCODE_ESCAPE,
    SDL_SCANCODE_5,
};

constexpr std::array<SDL_Scancode, 5> kMenuScancodes{
    SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT, SDL_SCANCODE_RETURN};

}  // namespace

Window::Window() = default;

void Window::show_error(const char* title, const char* message) noexcept {
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title, message, nullptr);
}

const std::string& Window::error() const noexcept {
#ifdef DREAM_WITH_VULKAN
    if (vulkan_)
        return vulkan_->error();
#endif
    return error_;
}

Window::~Window() {
    destroy();
}

bool Window::create(const char* title, int width, int height, bool want_validation,
                    float aspect_ratio, Backend backend, bool hidden) {
    // Gamepads are optional: a machine with none, or an SDL built without the subsystem, still
    // gets a window and a keyboard. Failing the whole launch over a missing joystick driver would
    // be a poor trade.
    backend_ = backend;
    error_.clear();
    gamepads_initialized_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    if (!gamepads_initialized_)
        SDL_ClearError();
    else
        input::supplement_controller_mappings();
    video_initialized_ = SDL_InitSubSystem(SDL_INIT_VIDEO);
    if (!video_initialized_) {
        error_ = std::string("SDL_Init: ") + SDL_GetError();
        return false;
    }
    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE;
    if (hidden)
        flags |= SDL_WINDOW_HIDDEN;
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
    if (backend_ == Backend::Vulkan) {
        auto swapchain = std::make_unique<vk::Swapchain>(*this);
        if (!swapchain->create(want_validation)) {
            error_ = swapchain->error();
            return false;
        }
        vulkan_ = std::move(swapchain);
    }
#endif
    return true;
}

void Window::set_aspect_ratio(std::uint32_t guest_w, std::uint32_t guest_h) {
    if (!guest_w && !guest_h)
        requested_aspect_.store(kFreeAspect);
    else if (guest_w && guest_h)
        requested_aspect_.store((std::uint64_t{guest_w} << 32) | guest_h);
}

void Window::apply_window_aspect() {
    const auto requested = requested_aspect_.load();
    if (!window_ || requested == applied_aspect_)
        return;
    if (requested == kFreeAspect) {
        // Dropping the constraint must preserve the current window size.
        if (SDL_SetWindowAspectRatio(window_, 0.0f, 0.0f))
            applied_aspect_ = requested;
        else
            std::fprintf(stderr, "SDL_SetWindowAspectRatio: %s\n", SDL_GetError());
        return;
    }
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

void Window::toggle_fullscreen() {
    // The SDL window owns the restored rectangle, monitor and maximized state.
    // No display mode means borderless desktop fullscreen on this display.
    const bool enter = !(SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN);
    if ((enter && !SDL_SetWindowFullscreenMode(window_, nullptr)) ||
        !SDL_SetWindowFullscreen(window_, enter)) {
        std::fprintf(stderr, "SDL fullscreen: %s\n", SDL_GetError());
    }
}

void Window::refresh_devices() {
    pads_.clear();
    devices_.clear();
    devices_.push_back("KEYBOARD");
    if (gamepads_initialized_)
        controllers_.refresh();
    for (const auto& info : controllers_.devices()) {
        devices_.push_back(info.name);
        if (auto* pad = controllers_.gamepad(info.key))
            pads_.push_back(pad);
    }
    ++device_revision_;
}

void Window::update_navigation(const bool* keys, bool blocked, bool menu_open) {
    // Keep navigation independent from the guest bindings, including on the
    // very first visit to the menu with an unconfigured arcade stick.
    std::array<bool, static_cast<unsigned>(Control::Count)> nav{};
    bool menu = false;
    for (const auto& info : controllers_.devices()) {
        auto button = [&](const char* code) {
            return controllers_.down(info.key, {BindSource::Button, code});
        };
        auto axis = [&](const char* code, int sign) {
            return controllers_.down(info.key, {BindSource::Axis, code, sign});
        };
        menu |= info.raw ? button("raw_b8") && button("raw_b9")
                         : button("guide") || (button("leftstick") && button("rightstick"));
        // Track buttons even when closed. A button bound to open the menu
        // must be released before it can confirm or back out of a page.
        const auto set = [&](Control c, bool yes) { nav[static_cast<unsigned>(c)] |= yes; };
        const char* x = info.raw ? "raw_a0" : "leftx";
        const char* y = info.raw ? "raw_a1" : "lefty";
        set(Control::Up, button(info.raw ? "raw_h0_up" : "dpup") || axis(y, -1));
        set(Control::Down, button(info.raw ? "raw_h0_down" : "dpdown") || axis(y, 1));
        set(Control::Left, button(info.raw ? "raw_h0_left" : "dpleft") || axis(x, -1));
        set(Control::Right, button(info.raw ? "raw_h0_right" : "dpright") || axis(x, 1));
        set(Control::A, button(info.raw ? "raw_b0" : "a"));
        set(Control::Back, button(info.raw ? "raw_b1" : "b"));
    }
    pad_menu_pressed_ = !blocked && menu && !pad_menu_held_;
    pad_menu_held_ = menu;
    for (unsigned i = 0; i < nav.size(); ++i) {
        const bool now = nav[i] || keys[kScancodes[i]];
        pressed_[i] = now && !held_[i] && !blocked;
        held_[i] = now;
        if (i >= menu_pad_.size() || menu_pad_[i] == nav[i])
            continue;
        menu_pad_[i] = nav[i];
        if (blocked || !menu_open || !event_cb_ || menu_keys_[i])
            continue;
        // The menu owns directional repeat. Emit only transitions of the combined
        // keyboard/controller state, without injecting into SDL's global queue.
        SDL_Event event{};
        event.type = nav[i] ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        event.key.down = nav[i];
        event.key.windowID = SDL_GetWindowID(window_);
        event.key.scancode = kMenuScancodes[i];
        event.key.key = SDL_GetKeyFromScancode(event.key.scancode, SDL_KMOD_NONE, false);
        event.key.mod = SDL_GetModState();
        event_cb_(&event, event_cb_user_);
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

void Window::begin_capture(const std::string& device) {
    capture_modifier_ = SDL_SCANCODE_UNKNOWN;
    capture_.begin(controllers_, device);
}

void Window::cancel_capture() noexcept {
    capture_.cancel();
}

bool Window::take_capture(Binding& out, bool& cancelled) noexcept {
    return capture_.take(out, cancelled);
}

bool Window::poll(bool menu_open) {
    const bool capture_poll = capturing();
    bool refresh = false;
    bool capture_frame = false;
    WindowShortcut slot_key = WindowShortcut::None;
    bool menu_press = false, back_press = false;
    bool lost_focus = false;
    input::InputMapper::Presses taps{};
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
            shortcut_enter_.fill(false);
            menu_keys_.fill(false);
            menu_press = back_press = false;
            slot_key = WindowShortcut::None;
        }
        if (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_KEY_UP) {
            const SDL_Scancode sc = ev.key.scancode;
            const bool enter = sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_KP_ENTER;
            const unsigned index = sc == SDL_SCANCODE_KP_ENTER ? 1u : 0u;
            if (enter && shortcut_enter_[index]) {
                if (ev.type == SDL_EVENT_KEY_UP)
                    shortcut_enter_[index] = false;
                continue;
            }
            if (ev.type == SDL_EVENT_KEY_DOWN) {
                const auto cmd = window_shortcut(ev.key, capture_poll);
                if (cmd != WindowShortcut::None) {
                    capture_modifier_ = SDL_SCANCODE_UNKNOWN;
                    if (enter)
                        shortcut_enter_[index] = true;
                    if (cmd == WindowShortcut::Fullscreen)
                        toggle_fullscreen();
                    if (cmd == WindowShortcut::Capture)
                        capture_frame = true;
                    if (!menu_open && focused_ && slot_key == WindowShortcut::None &&
                        (cmd == WindowShortcut::QuickSave || cmd == WindowShortcut::QuickLoad))
                        slot_key = cmd;
                    continue;
                }
            }
            const auto it = std::find(kMenuScancodes.begin(), kMenuScancodes.end(), sc);
            if (it != kMenuScancodes.end()) {
                const auto i = static_cast<std::size_t>(it - kMenuScancodes.begin());
                const bool down = ev.type == SDL_EVENT_KEY_DOWN;
                if (ev.key.repeat || menu_keys_[i] == down)
                    continue;
                menu_keys_[i] = down;
                if (menu_open && menu_pad_[i] && !capture_poll)
                    continue;
            }
            // Keep menu toggle/back out of ImGui's Tab focus and Escape handlers.
            // Rebinding takes precedence so Tab is bindable and Escape cancels.
            if (!capture_poll && (sc == SDL_SCANCODE_ESCAPE || mapper_.menu_key(sc, menu_open))) {
                if (focused_ && ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
                    if (sc == SDL_SCANCODE_ESCAPE) {
                        back_press = true;
                        if (escape_quits_)
                            running_ = false;
                    } else {
                        menu_press = true;
                    }
                }
                continue;
            }
        }
        if (event_cb_ && (!capture_poll || ev.type == SDL_EVENT_KEY_UP ||
                          ev.type == SDL_EVENT_WINDOW_FOCUS_LOST))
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
            case SDL_EVENT_GAMEPAD_REMAPPED:
            case SDL_EVENT_JOYSTICK_ADDED:
            case SDL_EVENT_JOYSTICK_REMOVED:
                refresh = true;
                break;
            case SDL_EVENT_WINDOW_FOCUS_LOST:
                lost_focus = true;
                focused_ = false;
                capture_.key_down(nullptr);
                break;
            case SDL_EVENT_WINDOW_FOCUS_GAINED:
                focused_ = true;
                break;
            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                if (const auto* code = SDL_GetGamepadStringForButton(
                        static_cast<SDL_GamepadButton>(ev.gbutton.button)))
                    mapper_.button_down(taps, ev.gbutton.which, code);
                break;
            case SDL_EVENT_JOYSTICK_BUTTON_DOWN:
                if (!SDL_IsGamepad(ev.jbutton.which))
                    mapper_.button_down(taps, ev.jbutton.which,
                                        "raw_b" + std::to_string(ev.jbutton.button));
                break;
            case SDL_EVENT_KEY_DOWN:
                if (capture_poll) {
                    if (ev.key.repeat)
                        break;
                    const auto sc = ev.key.scancode;
                    if (sc == SDL_SCANCODE_LCTRL || sc == SDL_SCANCODE_RCTRL ||
                        sc == SDL_SCANCODE_LALT || sc == SDL_SCANCODE_RALT)
                        capture_modifier_ = sc;
                    else
                        capture_.key_down(sc == SDL_SCANCODE_ESCAPE ? nullptr
                                                                    : SDL_GetScancodeName(sc));
                } else if (!ev.key.repeat)
                    mapper_.key_down(taps, ev.key.scancode);
                break;
            case SDL_EVENT_KEY_UP:
                if (capture_poll && capture_modifier_ &&
                    capture_modifier_ == static_cast<int>(ev.key.scancode)) {
                    capture_modifier_ = SDL_SCANCODE_UNKNOWN;
                    capture_.key_down(SDL_GetScancodeName(ev.key.scancode));
                }
                break;
            default:
                break;
        }
    }

    if (running_)
        apply_window_aspect();

    // SDL sends both joystick and gamepad notifications for a mapped device.
    // Reconcile once, after the complete batch, retaining unaffected handles.
    if (refresh)
        refresh_devices();
    controllers_.update();
    capture_.poll(controllers_);

    std::array<bool, SDL_SCANCODE_COUNT> keyboard{};
    int count = 0;
    if (const bool* state = SDL_GetKeyboardState(&count); state && focused_)
        std::copy_n(state, std::min(count, static_cast<int>(keyboard.size())), keyboard.begin());
    keyboard[SDL_SCANCODE_F11] = false;
    keyboard[SDL_SCANCODE_F7] = keyboard[SDL_SCANCODE_F8] = false;
    if (shortcut_enter_[0])
        keyboard[SDL_SCANCODE_RETURN] = false;
    if (shortcut_enter_[1])
        keyboard[SDL_SCANCODE_KP_ENTER] = false;
    const bool blocked = capture_poll || !focused_;
    update_navigation(keyboard.data(), blocked, menu_open);
    // Track the pad's Back button across transitions, but only use it for
    // navigation while a menu owns input. In play it is an arcade button.
    auto& back = pressed_[static_cast<unsigned>(Control::Back)];
    back = (menu_open && back) || (back_press && !blocked);
    pressed_[static_cast<unsigned>(Control::Capture)] = capture_frame;
    pressed_[static_cast<unsigned>(Control::QuickSave)] = slot_key == WindowShortcut::QuickSave;
    pressed_[static_cast<unsigned>(Control::QuickLoad)] = slot_key == WindowShortcut::QuickLoad;
    mapper_.update(controllers_, keyboard.data(), blocked || lost_focus, menu_open, menu_press,
                   taps);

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
        if (!blocked) {
            if (key_[i].source == BindSource::Key && keyboard[key_[i].code])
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

    return running_;
}

void Window::set_arcade_input(const ArcadeInputMap& map) {
    arcade_map_ = map;
    mapper_.configure(map);
}

bool Window::arcade_held(ArcadeAction a) const noexcept {
    return mapper_.held(a);
}

bool Window::arcade_pressed(ArcadeAction a) const noexcept {
    return mapper_.pressed(a);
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

void Window::destroy() {
#ifdef DREAM_WITH_VULKAN
    vulkan_.reset();
#endif
    capture_.cancel();
    controllers_.clear();
    pads_.clear();
    focused_ = true;
    pad_menu_pressed_ = pad_menu_held_ = false;
    devices_.clear();
    if (window_) {
        SDL_DestroyWindow(window_);
        window_ = nullptr;
    }
    shortcut_enter_.fill(false);
    menu_keys_.fill(false);
    menu_pad_.fill(false);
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

void sleep_precise_ns(std::uint64_t ns) noexcept {
    SDL_DelayPrecise(ns);
}

}  // namespace dream::render
