#include <atomic>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "boot/boot_video.h"
#include "netplay/lobby_window.h"
#include "netplay/playback.h"
#include "netplay/room.h"
#include "netplay/session_profile.h"
#include "netplay/window_input.h"
#include "netplay/window_video.h"
#include <SDL3/SDL.h>

namespace dream::netplay {
namespace {

class OutputBridge final : public OutputSink {
public:
    OutputBridge(const boot::Patches& patches, bool video, unsigned volume)
        : patches_(patches), video_(video), audio_(volume) {}

    std::atomic<bool> closing{false};
    boot::VideoQueue queue;
    WindowVideo pictures;

    void set_timing(std::string text) override {
        std::lock_guard lock(timing_mutex_);
        pending_timing_ = std::move(text);
    }
    std::string take_timing() {
        std::lock_guard lock(timing_mutex_);
        return std::exchange(pending_timing_, {});
    }

    void pump() override {
        if (closing)
            throw std::runtime_error("local player left");
        audio_.check();
    }
    std::uint32_t input() override { return video_ ? consume_window_input(queue) : 0; }
    void attach(aica::Aica& guest) override { audio_.attach(guest); }
    void sample() override { audio_.tick(); }
    void confirm(int n) override { audio_.confirm(n); }
    void begin(int n, bool preview, Inputs keys) override {
        if (video_)
            pictures.begin(n, preview, keys);
        if (!preview)
            audio_.begin(n);
    }
    void end(const AudioSources& sources) override { audio_.end(sources); }
    void vblank(std::uint64_t frame, std::uint64_t cycles) override {
        if (video_)
            pictures.vblank(frame, cycles);
    }
    void set_levels(AudioLevels levels) { audio_.set_levels(levels); }
    bool can_reuse(const Output& out) const override {
        // History does not retain the submitted image. Recreate draws during
        // correction, even if an unread input would otherwise allow reuse.
        return !video_ || !out.draws;
    }
    void reused(int frame) override {
        if (video_)
            pictures.begin(frame, false);
    }
    void draw(std::span<const std::uint32_t> words, const std::uint32_t* regs,
              System& sys) override {
        if (!video_ || words.size() <= 8 || (regs[0x060 / 4] & 0x01000000u))
            return;
        pictures.stage(snapshots_.draw(sys, regs, words, patches_));
    }
    void publish(bool preview) override {
        if (video_)
            pictures.publish(preview, queue);
    }

private:
    std::mutex timing_mutex_;
    std::string pending_timing_;
    const boot::Patches& patches_;
    bool video_;
    Playback audio_;
    boot::VideoSnapshots snapshots_;
};

void poll_controls(render::Window& window, boot::VideoQueue& queue) {
    using render::ArcadeAction;
    using Queue = boot::VideoQueue;
    if (window.arcade_pressed(ArcadeAction::SysToggleFps))
        queue.requests.fetch_xor(Queue::ToggleFps);
    if (window.arcade_pressed(ArcadeAction::SysScreenshot))
        queue.requests.fetch_or(Queue::Screenshot);
    if (window.pressed(render::Control::Capture))
        queue.requests.fetch_or(Queue::Capture);
}

// A local overlay never pauses the other player or the rollback clock. The
// window thread owns input capture, the graphics thread posts menu actions.
struct MatchMenu {
    enum : unsigned { Resume = 1, Leave = 2, Bindings = 4, Capture = 8, Cancel = 16 };
    boot::Live& live;
    OutputBridge& bridge;
    std::atomic<bool> open{false};
    std::atomic<unsigned> pending{};
    std::uint64_t devices;

    MatchMenu(boot::Live& video, OutputBridge& output)
        : live(video), bridge(output), devices(live.window.device_revision()) {
        live.imgui.sync_devices(live.window.input_devices());
        live.window.set_escape_quits(false);
        live.window.set_event_callback(
            [](const void* ev, void* ctx) {
                auto& menu = *static_cast<MatchMenu*>(ctx);
                const auto type = static_cast<const SDL_Event*>(ev)->type;
                if (menu.open && type != SDL_EVENT_TEXT_INPUT && type != SDL_EVENT_TEXT_EDITING)
                    menu.live.imgui.enqueue_sdl_event(ev);
            },
            this);
    }

    ~MatchMenu() {
        live.window.set_event_callback(nullptr, nullptr);
        live.window.cancel_capture();
    }

    void apply(const render::ui::ImGuiOverlay::Actions& actions) {
        if (actions.presentation_changed)
            live.update_presentation();
        bridge.set_levels(live.imgui.audio_levels());
        unsigned bits = 0;
        if (actions.resume)
            bits |= Resume;
        if (actions.quit)
            bits |= Leave;
        if (actions.bindings_changed)
            bits |= Bindings;
        if (actions.request_capture)
            bits |= Capture;
        if (actions.cancel_capture)
            bits |= Cancel;
        if (bits)
            pending.fetch_or(bits);
    }

    bool poll(bool& closed) {
        auto& window = live.window;
        auto& ui = live.imgui;
        const auto flags = pending.exchange(0);
        if (flags & Leave)
            return false;
        if (flags & Resume)
            open = false;
        if (flags & Cancel)
            window.cancel_capture();
        if ((flags & Capture) && ui.capture_pending())
            window.begin_capture(ui.capture_device());
        if (!window.poll(open)) {
            closed = true;
            return false;
        }
        if (devices != window.device_revision()) {
            devices = window.device_revision();
            ui.sync_devices(window.input_devices());
        }
        render::Binding binding{};
        bool cancelled = false;
        const bool captured = window.take_capture(binding, cancelled);
        if (captured)
            ui.finish_capture(binding, cancelled);
        if ((flags & Bindings) || (captured && !cancelled))
            window.set_arcade_input(ui.take_arcade_input());

        const bool capture = captured || window.capturing() || ui.capture_pending();
        const bool was_open = open;
        if (!capture &&
            (window.arcade_pressed(render::ArcadeAction::SysMenu) || window.pad_menu_pressed())) {
            if (!was_open)
                ui.reopen_menu();
            open = !was_open;
        } else if (!capture && window.pressed(render::Control::Back)) {
            if (!was_open)
                return false;
            if (!ui.handle_back())
                open = false;
        }
        if (!capture)
            poll_controls(window, bridge.queue);
        if (was_open || open || capture || (flags & Resume))
            bridge.queue.clear_input();
        else
            publish_window_input(window, bridge.queue);
        return true;
    }
};

void display(boot::Live& live, boot::VideoQueue& queue, MatchMenu& menu) {
    boot::VideoWork work;
    bool shown = false;
    int timeout_ms = 16;
    for (;;) {
        using Status = boot::VideoQueue::TakeStatus;
        const auto status = queue.take_or_timeout(work, timeout_ms);
        if (status == Status::Closed)
            break;
        const bool visible = menu.open;
        if (status == Status::Timeout) {
            timeout_ms = 16;
            // Keep Tab usable at a load barrier, including the first cold boot.
            if (visible || shown) {
                // The match keeps running. Dimming only these redraws would
                // alternate the backdrop between normal and half brightness.
                const auto actions = live.redraw(visible, false);
                if (visible)
                    menu.apply(actions);
                if (!live.error.empty())
                    throw std::runtime_error(live.error);
            }
            shown = visible;
            continue;
        }
        const boot::VideoState* scanout = std::get_if<boot::VideoState>(&work);
        if (!scanout) {
            auto& job = std::get<boot::VideoRender>(work);
            const auto before = live.rendered;
            if (!live.render(job))
                throw std::runtime_error(live.error);
            if (live.rendered == before)
                continue;
            job.state.regs[0x050 / 4] = job.address;
            scanout = &job.state;
        }
        const auto actions = live.present(*scanout, queue.requests.exchange(0), visible);
        // A 16 ms timeout can beat the next 60 Hz scan-out. Give it one
        // missed refresh before falling back to UI-only redraws during waits.
        timeout_ms = visible ? 32 : 16;
        if (visible)
            menu.apply(actions);
        shown = visible;
        if (!live.error.empty())
            throw std::runtime_error(live.error);
    }
}

}  // namespace

int run_window(const SessionProfile& session, bool window, unsigned volume,
               const std::function<int(OutputSink&)>& run) {
    if (!window) {
        OutputBridge audio(session.patches, false, volume);
        return run(audio);
    }
    render::Window host;
    boot::Live live(host);
    start_window(live, session);
    bool closed = false;
    return play_window(live, session, volume, run, closed);
}

void start_window(boot::Live& live, const SessionProfile& session) {
    auto& host = live.window;
    const std::string title = std::string(session.game.title) + " - P2P";
    const bool hidden = SDL_getenv("DREAM_LAN_HIDDEN") != nullptr;
    // Offline first-run migration may create config.toml. A match only
    // reads an existing profile and otherwise uses the built-in defaults.
    std::error_code ec;
    live.imgui.set_crop(session.game.crop);
    live.imgui.set_match_mode(session.crop_enabled);
    live.imgui.set_game_menu(title, {});
    live.imgui.set_audio_groups_available(session.game.audio_sources != nullptr);
    if (std::filesystem::is_regular_file(session.profile.settings_path, ec))
        live.imgui.set_config_path(session.profile.settings_path.string());
    live.imgui.set_sprite_filters_available(false);
    live.show_fps = false;
    if (hidden && !host.is_open() &&
        !host.create(title.c_str(), 960, 720, false, 0.f, render::kDefaultBackend, true))
        throw std::runtime_error(host.error());
    if (!live.start(0, false, title, session.patches))
        throw std::runtime_error(live.error);
    SDL_SetWindowTitle(host.sdl_window(), title.c_str());
    // Keep sprite tagging out of synchronized state on both peers.
    live.update_presentation();
    host.set_arcade_input(live.imgui.take_arcade_input());
}

int play_window(boot::Live& live, const SessionProfile& session, unsigned volume,
                const std::function<int(OutputSink&)>& run, bool& closed) {
    auto& host = live.window;
    const std::string prefix = std::string(session.game.title) + " - ";
    const bool hidden = SDL_getenv("DREAM_LAN_HIDDEN") != nullptr;
    OutputBridge bridge(session.patches, true, volume);
    bridge.set_levels(live.imgui.audio_levels());
    MatchMenu menu(live, bridge);
    int result = 1;
    std::exception_ptr error, graphics_error;
    std::atomic<bool> graphics_done{false};
    std::jthread guest([&] {
        try {
            result = run(bridge);
        } catch (...) {
            error = std::current_exception();
        }
        bridge.queue.close();
    });
    // The LAN target uses DX11. As in offline play, keep SDL event polling
    // responsive even when drawing or presenting is blocked by the driver.
    static_assert(!render::requires_window_thread(render::kDefaultBackend));
    std::jthread graphics;
    try {
        graphics = std::jthread([&] {
            try {
                display(live, bridge.queue, menu);
            } catch (...) {
                graphics_error = std::current_exception();
                bridge.closing = true;
            }
            graphics_done = true;
        });
        std::string shown_timing;
        while (!graphics_done) {
            if (!menu.poll(closed)) {
                bridge.closing = true;
                bridge.queue.close(true);
                break;
            }
            auto timing = bridge.take_timing();
            if (!timing.empty() && timing != shown_timing &&
                SDL_SetWindowTitle(host.sdl_window(), (prefix + timing).c_str())) {
                shown_timing = std::move(timing);
                if (hidden)
                    std::fprintf(stderr, "LAN title %s\n", SDL_GetWindowTitle(host.sdl_window()));
            }
            render::sleep_precise_ns(2'000'000);
        }
    } catch (...) {
        bridge.closing = true;
        bridge.queue.close(true);
        throw;
    }
    guest.join();
    graphics.join();
    if (graphics_error)
        std::rethrow_exception(graphics_error);
    std::fprintf(stderr,
                 "AV published=%u preview=%u replaced=%llu shown=%llu decoded=%llu stalls=%llu "
                 "repeat=%u rendered=%llu\n",
                 bridge.pictures.published, bridge.pictures.previews,
                 bridge.queue.skipped_renders + bridge.queue.skipped_presents, live.presented,
                 live.decoded_frames, live.stress.stalls, bridge.pictures.repeats, live.rendered);
    if (error)
        std::rethrow_exception(error);
    return result;
}
}  // namespace dream::netplay
