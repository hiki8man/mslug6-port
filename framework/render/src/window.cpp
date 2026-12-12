// See window.h.
#include "dream/render/window.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

#include <SDL3/SDL.h>

#include "window_shortcuts.h"
#include "input/controller_db.h"
#ifdef DREAM_WITH_VULKAN
#include "dream/render/vk/swapchain.h"
#endif

namespace dream::render {

namespace {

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
    SDL_SCANCODE_UNKNOWN,    SDL_SCANCODE_F10,  SDL_SCANCODE_TAB,  SDL_SCANCODE_ESCAPE,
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
                    float aspect_ratio, Backend backend) {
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
    bool capture_frame = false;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST)
            shortcut_enter_.fill(false);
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
                const auto cmd = window_shortcut(ev.key, capturing_ || captured_this_poll);
                if (cmd != WindowShortcut::None) {
                    if (enter)
                        shortcut_enter_[index] = true;
                    if (cmd == WindowShortcut::Fullscreen)
                        toggle_fullscreen();
                    if (cmd == WindowShortcut::Capture)
                        capture_frame = true;
                    continue;
                }
            }
        }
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
    const auto key_down = [&](int key) {
        if (key == SDL_SCANCODE_F11 || (key == SDL_SCANCODE_RETURN && shortcut_enter_[0]) ||
            (key == SDL_SCANCODE_KP_ENTER && shortcut_enter_[1]))
            return false;
        return keys && keys[key];
    };
    for (unsigned i = 0; i < static_cast<unsigned>(Control::Count); ++i) {
        const bool was = held_[i];
        bool now = key_down(kScancodes[i]);
        if (kNavButtons[i] != SDL_GAMEPAD_BUTTON_INVALID)
            for (SDL_Gamepad* g : pads_)
                if (g && SDL_GetGamepadButton(g, kNavButtons[i]))
                    now = true;
        held_[i] = now;
        pressed_[i] = now && !was;
    }

    pressed_[static_cast<unsigned>(Control::Capture)] = capture_frame;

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
            if (key_[i].source == BindSource::Key && key_down(key_[i].code))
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
            return key_down(r.code);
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

void Window::destroy() {
#ifdef DREAM_WITH_VULKAN
    vulkan_.reset();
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
    shortcut_enter_.fill(false);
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
