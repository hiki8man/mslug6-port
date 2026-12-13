#include "boot/boot_window.h"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <thread>

#include "boot/arcade_settings.h"
#include "boot/boot_video.h"
#include "patches/patches.h"

namespace dream::boot {
namespace {

using Clock = std::chrono::steady_clock;

void report_times(const char* label, std::vector<double>& samples) {
    if (samples.empty())
        return;
    std::sort(samples.begin(), samples.end());
    std::printf("video bench %s: %zu samples, CPU ms p50 %.3f, p99 %.3f, max %.3f\n", label,
                samples.size(), samples[(samples.size() - 1) / 2],
                samples[(samples.size() - 1) * 99 / 100], samples.back());
}

}  // namespace

WindowExit run_window(Live& live, VideoQueue& video, Patches& patches, ArcadeSettings* arcade,
                      WindowRunState& state, const std::function<bool()>& run_guest) {
    using render::ArcadeAction;
    using render::Control;
    enum Action : unsigned {
        Capture = 1,
        CancelCapture = 2,
        Bindings = 4,
        Resume = 8,
        Restart = 16,
        Quit = 32,
        RestartRenderer = 64
    };
    std::atomic<unsigned> actions{0};
    std::atomic<bool> guest_done{false};
    std::atomic<bool> video_failed{false};
    std::atomic<bool> menu_open{false};
    bool rearm_escape = false;
    bool restart = false;
    bool restart_renderer = false;

    struct EventBridge {
        Live& live;
        const std::atomic<bool>& menu_open;
    } event_bridge{live, menu_open};
    auto device_revision = live.window.device_revision();
    live.imgui.sync_devices(live.window.input_devices());
    // A soft reset can end the previous run while its binding dialog is waiting.
    live.window.cancel_capture();
    live.window.set_escape_quits(true);
    live.window.set_event_callback(
        [](const void* ev, void* user) {
            const auto& bridge = *static_cast<EventBridge*>(user);
            if (bridge.menu_open.load())
                bridge.live.imgui.enqueue_sdl_event(ev);
        },
        &event_bridge);

    const auto request_close = [&] {
        state.close_requested = true;
        video.close(true);
    };
    const auto post_actions = [&](const render::ui::ImGuiOverlay::Actions& act) {
        if (act.crop_448p_changed)
            live.set_crop_448p(act.crop_448p_value);
        if (act.video_filter)
            live.set_video_filter(*act.video_filter);
        if (act.live_patch)
            patches.request_live_change(act.live_patch->first, act.live_patch->second);
        if (arcade && act.arcade_setting)
            arcade->request(*act.arcade_setting);
        unsigned pending = 0;
        if (act.request_capture)
            pending |= Capture;
        if (act.cancel_capture)
            pending |= CancelCapture;
        if (act.bindings_changed)
            pending |= Bindings;
        if (act.resume)
            pending |= Resume;
        if (act.restart)
            pending |= Restart;
        if (act.restart_renderer)
            pending |= RestartRenderer;
        if (act.quit)
            pending |= Quit;
        if (pending)
            actions.fetch_or(pending);
    };

    const auto set_menu_open = [&](bool open) {
        menu_open.store(open);
        live.window.set_escape_quits(false);
        rearm_escape = !open;
        video.notify();
    };

    std::vector<double> render_times, present_times;
    const auto measure = [&](std::uint64_t frame) {
        return live.stress.point == VideoStress::Point::Baseline && frame >= live.stress.first &&
               frame <= live.stress.last;
    };
    const bool on_window_thread = render::requires_window_thread(live.window.backend());
    Clock::time_point next_paused_present{};
    using Status = VideoQueue::TakeStatus;
    const auto process_video = [&](int timeout_ms) {
        VideoWork work;
        const auto status = video.take_or_timeout(work, timeout_ms);
        if (status == Status::Closed)
            return status;
        live.show_slot_notice(video.take_slot_notice());
        if (status == Status::Work) {
            if (auto* job = std::get_if<VideoSlotJob>(&work)) {
                // Handle the barrier even while paused. A rejected readback must
                // leave the last successfully saved slot intact.
                bool ok = false;
                try {
                    ok = job->request == SlotRequest::Save ? live.save_frame()
                                                           : live.reset_for_load();
                } catch (const std::bad_alloc&) {
                    ok = false;
                }
                job->done.set_value(ok);
            } else if (auto* draw = std::get_if<VideoRender>(&work)) {
                const bool sample = measure(draw->state.frame);
                const auto start = sample ? Clock::now() : Clock::time_point{};
                const bool result = live.render(*draw);
                if (sample && result)
                    render_times.push_back(
                        std::chrono::duration<double, std::milli>(Clock::now() - start).count());
                if (draw->done)
                    draw->done->set_value(result);
            } else if (!state.paused.load()) {
                const auto& display = std::get<VideoState>(work);
                const bool sample = measure(display.frame);
                const auto start = sample ? Clock::now() : Clock::time_point{};
                const auto before = live.presented;
                const auto overlay_actions =
                    live.present(display, video.guest_cycles.load(), video.requests.exchange(0),
                                 menu_open.load());
                if (sample && live.presented != before)
                    present_times.push_back(
                        std::chrono::duration<double, std::milli>(Clock::now() - start).count());
                post_actions(overlay_actions);
            }
        }
        if (state.paused.load() && !state.close_requested.load()) {
            if (on_window_thread) {
                const auto now = Clock::now();
                if (now < next_paused_present)
                    return status;
                next_paused_present = now + std::chrono::milliseconds(16);
            }
            post_actions(live.present_paused(menu_open.load(), video.requests.exchange(0)));
        }
        return status;
    };

    std::thread graphics, emulation;
    try {
        if (!on_window_thread) {
            graphics = std::thread([&] {
                try {
                    while (process_video(state.paused.load() ? 16 : 50) != Status::Closed) {
                    }
                } catch (const std::exception& error) {
                    std::fprintf(stderr, "graphics thread: %s\n", error.what());
                    video_failed = true;
                    request_close();
                } catch (...) {
                    video_failed = true;
                    request_close();
                }
            });
        }
        state.pacing_start = std::chrono::steady_clock::now();
        emulation = std::thread([&] {
            video.close(run_guest());
            guest_done = true;
        });

        while (!guest_done.load() && !state.close_requested.load()) {
            const unsigned pending = actions.exchange(0);
            if (pending & (Restart | RestartRenderer | Quit)) {
                restart = (pending & Restart) != 0;
                restart_renderer = (pending & RestartRenderer) != 0;
                request_close();
                break;
            }
            if (pending & Resume)
                set_menu_open(false);
            if (pending & CancelCapture)
                live.window.cancel_capture();
            if ((pending & Capture) && live.imgui.capture_pending())
                live.window.begin_capture(live.imgui.capture_device());
            if (!live.window.poll(menu_open.load())) {
                request_close();
                break;
            }
            if (device_revision != live.window.device_revision()) {
                device_revision = live.window.device_revision();
                live.imgui.sync_devices(live.window.input_devices());
            }
            render::Binding cap{};
            bool cap_cancelled = false;
            const bool captured = live.window.take_capture(cap, cap_cancelled);
            if (captured)
                live.imgui.finish_capture(cap, cap_cancelled);
            if ((pending & Bindings) || (captured && !cap_cancelled)) {
                live.window.set_arcade_input(live.imgui.take_arcade_input());
                if (!live.bindings_path.empty())
                    live.save_arcade_input();
            }

            const bool capturing =
                captured || live.window.capturing() || live.imgui.capture_pending();
            if (!capturing && live.window.arcade_pressed(ArcadeAction::SysPause)) {
                state.paused.store(!state.paused.load());
                video.notify();
            }
            if (!capturing && !menu_open.load()) {
                const bool save = live.window.pressed(Control::QuickSave);
                const bool load = live.window.pressed(Control::QuickLoad);
                if (save != load) {
                    auto idle = SlotRequest::None;
                    video.slot_request.compare_exchange_strong(
                        idle, save ? SlotRequest::Save : SlotRequest::Load);
                }
            }
            if (!capturing && (live.window.arcade_pressed(ArcadeAction::SysMenu) ||
                               live.window.pad_menu_pressed())) {
                const bool open = !menu_open.load();
                if (open)
                    live.imgui.reopen_menu();
                set_menu_open(open);
            } else if (menu_open.load() && !capturing && live.window.pressed(Control::Back)) {
                if (!live.imgui.handle_back())
                    set_menu_open(false);
                else
                    video.notify();
            }
            if (rearm_escape && !live.window.held(Control::Back)) {
                rearm_escape = false;
                live.window.set_escape_quits(true);
            }

            if (!capturing) {
                if (live.window.arcade_pressed(ArcadeAction::SysToggleFps))
                    video.requests.fetch_xor(VideoQueue::ToggleFps);
                if (live.window.arcade_pressed(ArcadeAction::SysScreenshot))
                    video.requests.fetch_or(VideoQueue::Screenshot);
                if (live.window.pressed(Control::Capture))
                    video.requests.fetch_or(VideoQueue::Capture);
            }
            if (!state.paused.load()) {
                maple::ControllerState input1, input2;
                bool coin1 = false, coin2 = false;
                if (!menu_open.load())
                    live.read_controls(input1, input2, coin1, coin2);
                video.publish_input(input1, input2, coin1, coin2);
            }
            if (on_window_thread) {
                // Bound each batch so the event loop stays responsive under heavy load.
                bool did_work = false;
                for (unsigned i = 0; i < 4; ++i) {
                    if (process_video(0) != Status::Work)
                        break;
                    did_work = true;
                }
                if (!did_work)
                    render::sleep_precise_ns(1'000'000);
            } else {
                render::sleep_precise_ns(2'000'000);
            }
        }
        if (on_window_thread && !state.close_requested.load()) {
            while (process_video(0) == Status::Work) {
            }
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "window thread: %s\n", e.what());
        video_failed = true;
        request_close();
    }

    state.paused.store(false);
    live.window.set_event_callback(nullptr, nullptr);
    if (emulation.joinable())
        emulation.join();
    if (graphics.joinable())
        graphics.join();
    report_times("draw", render_times);
    report_times("present", present_times);
    if (video_failed.load())
        return WindowExit::Failed;
    if (restart_renderer)
        return WindowExit::RestartRenderer;
    if (restart)
        return WindowExit::Restart;
    return state.close_requested.load() ? WindowExit::Closed : WindowExit::GuestStopped;
}

}  // namespace dream::boot
