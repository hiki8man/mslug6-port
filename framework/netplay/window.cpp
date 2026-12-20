#include <atomic>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <thread>

#include "boot/boot_video.h"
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
    void end() override { audio_.end(); }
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
    const boot::Patches& patches_;
    bool video_;
    Playback audio_;
    boot::VideoSnapshots snapshots_;
};

void poll_controls(render::Window& window, boot::VideoQueue& queue) {
    using render::ArcadeAction;
    using Queue = boot::VideoQueue;
    publish_window_input(window, queue);
    if (window.arcade_pressed(ArcadeAction::SysToggleFps))
        queue.requests.fetch_xor(Queue::ToggleFps);
    if (window.arcade_pressed(ArcadeAction::SysScreenshot))
        queue.requests.fetch_or(Queue::Screenshot);
    if (window.pressed(render::Control::Capture))
        queue.requests.fetch_or(Queue::Capture);
}

void display(boot::Live& live, boot::VideoQueue& queue) {
    boot::VideoWork work;
    while (queue.take(work)) {
        auto& job = std::get<boot::VideoRender>(work);
        const auto before = live.rendered;
        if (!live.render(job))
            throw std::runtime_error(live.error);
        if (live.rendered == before)
            continue;
        // LAN publishes a complete selected draw, including runahead. The
        // guest's current scan-out can still point at the other buffer.
        // Redirect only this private register copy. Never write back to VRAM.
        job.state.regs[0x050 / 4] = job.address;
        live.present(job.state, queue.requests.exchange(0));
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
    const std::string title = std::string(session.game.title) + " - LAN";
    // Offline first-run migration may create config.toml. A match only
    // reads an existing profile and otherwise uses the built-in defaults.
    std::error_code ec;
    if (std::filesystem::is_regular_file(session.profile.settings_path, ec))
        live.imgui.set_config_path(session.profile.settings_path.string());
    live.show_fps = false;
    if (SDL_getenv("DREAM_LAN_HIDDEN") &&
        !host.create(title.c_str(), 960, 720, false, 0.f, render::kDefaultBackend, true))
        throw std::runtime_error(host.error());
    if (!live.start(0, false, title, session.patches))
        throw std::runtime_error(live.error);
    // Keep sprite tagging out of synchronized state on both peers.
    live.update_presentation();
    host.set_arcade_input(live.imgui.take_arcade_input());

    OutputBridge bridge(session.patches, true, volume);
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
                display(live, bridge.queue);
            } catch (...) {
                graphics_error = std::current_exception();
                bridge.closing = true;
            }
            graphics_done = true;
        });
        while (!graphics_done) {
            if (!host.poll(false)) {
                bridge.closing = true;
                bridge.queue.close(true);
                break;
            }
            poll_controls(host, bridge.queue);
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
                 "AV published=%u preview=%u replaced=%llu shown=%llu decoded=%llu stalls=%llu\n",
                 bridge.pictures.published, bridge.pictures.previews, bridge.queue.skipped_renders,
                 live.presented, live.decoded_frames, live.stress.stalls);
    if (error)
        std::rethrow_exception(error);
    return result;
}
}  // namespace dream::netplay
