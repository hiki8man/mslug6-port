#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include "dream/render/background.h"
#include "dream/render/dx11/renderer.h"

#include "netplay/playback.h"
#include "netplay/room.h"
#include <SDL3/SDL.h>

namespace dream::netplay {
namespace {
using namespace render;
struct Picture {
    std::array<std::uint32_t, 2048> regs{};
    std::vector<std::uint32_t> ta;
    std::vector<std::uint8_t> ram;
    int frame = -1;
};

std::uint32_t key(SDL_Scancode s) {
    switch (s) {
        case SDL_SCANCODE_5:
            return coin;
        case SDL_SCANCODE_1:
            return 8;
        case SDL_SCANCODE_W:
        case SDL_SCANCODE_UP:
            return 16;
        case SDL_SCANCODE_S:
        case SDL_SCANCODE_DOWN:
            return 32;
        case SDL_SCANCODE_A:
        case SDL_SCANCODE_LEFT:
            return 64;
        case SDL_SCANCODE_D:
        case SDL_SCANCODE_RIGHT:
            return 128;
        case SDL_SCANCODE_J:
            return 4;
        case SDL_SCANCODE_K:
            return 2;
        case SDL_SCANCODE_L:
            return 1;
        case SDL_SCANCODE_U:
            return 1024;
        case SDL_SCANCODE_I:
            return 512;
        case SDL_SCANCODE_O:
            return 256;
        default:
            return 0;
    }
}
class OutputBridge final : public OutputSink {
public:
    explicit OutputBridge(bool video, unsigned volume) : video_(video), audio_(volume) {}
    std::atomic<bool> closing{false}, done{false};
    std::atomic<std::uint32_t> held{}, pressed{};
    void pump() override {
        if (closing)
            throw std::runtime_error("local player left");
        audio_.check();
    }
    std::uint32_t input() override { return held.load() | pressed.exchange(0); }
    void attach(aica::Aica& guest) override { audio_.attach(guest); }
    void sample() override { audio_.tick(); }
    void confirm(int n) override { audio_.confirm(n); }
    void begin(int n, bool preview) override {
        if (!preview) {
            corrected_ |= n <= last_real_;
            last_real_ = n;
        }
        frame_ = n;
        preview_ = preview;
        if (!preview)
            audio_.begin(n);
    }
    void end() override { audio_.end(); }
    bool can_reuse(const Output& out) const override {
        // Audio is still in its unconfirmed slot. A video replay would also
        // need the submitted VRAM contents. Re-execute instead of retaining
        // an extra 8 MiB image per draw in the history.
        return !video_ || !out.draws;
    }
    void reused(int frame) override {
        corrected_ = true;
        last_real_ = frame;
    }
    void draw(std::span<const std::uint32_t> words, const std::uint32_t* regs,
              const std::uint8_t* ram) override {
        if (!video_ || words.size() <= 8 || (regs[0x60 / 4] & 0x01000000u))
            return;
        auto& p = staged_[preview_];
        p.frame = frame_;
        p.ta.assign(words.begin(), words.end());
        std::copy_n(regs, p.regs.size(), p.regs.begin());
        p.ram.assign(ram, ram + (8u << 20));
    }
    void publish(bool preview) override {
        if (!video_)
            return;
        // Keep only the last usable TA list from each branch. No GPU object
        // or pointer into live guest memory crosses the thread boundary.
        const bool use = preview && staged_[1].frame >= 0;
        auto& next = staged_[use];
        if (next.frame >= 0 && (corrected_ || next.frame != last_published_)) {
            last_published_ = next.frame;
            std::lock_guard guard(lock_);
            if (ready_.frame >= 0)
                ++replaced;
            if (use)
                ++previews;
            ++published;
            std::swap(next, ready_);
        }
        for (auto& p : staged_) p.frame = -1;
        corrected_ = false;
    }
    bool take(Picture& p) {
        std::lock_guard guard(lock_);
        if (ready_.frame < 0)
            return false;
        std::swap(p, ready_);
        ready_.frame = -1;
        return true;
    }
    unsigned published = 0, previews = 0, replaced = 0;

private:
    bool video_, preview_ = false, corrected_ = false;
    int last_real_ = -1, last_published_ = -1;
    int frame_ = -1;
    Playback audio_;
    std::array<Picture, 2> staged_;
    Picture ready_;
    std::mutex lock_;
};

struct Video {
    Video() {
        if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
            throw std::runtime_error(SDL_GetError());
    }
    ~Video() {
        if (window)
            SDL_DestroyWindow(window);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
    SDL_Window* window = nullptr;
};

void inputs(OutputBridge& bridge, SDL_Window* w) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
            bridge.closing = true;
        if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST)
            bridge.pressed = 0;
        if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) {
            const auto s = e.key.scancode;
            if (s == SDL_SCANCODE_ESCAPE)
                bridge.closing = true;
            if (s == SDL_SCANCODE_F11)
                SDL_SetWindowFullscreen(w, !(SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN));
            bridge.pressed.fetch_or(key(s));
        }
    }
    unsigned mask = 0;
    if (SDL_GetKeyboardFocus() == w) {
        int count = 0;
        const auto* states = SDL_GetKeyboardState(&count);
        for (int i = 0; i < count; ++i)
            if (states[i])
                mask |= key(static_cast<SDL_Scancode>(i));
    }
    bridge.held = mask;
}

bool render_frame(Picture& p, SDL_Window* w, dx11::Renderer& gpu, dx11::Target& target,
                  DisplayList& list) {
    const auto* regs = p.regs.data();
    list.reset();
    list.feed_stream(p.ta.data(), p.ta.size());
    auto& scene = list.frame();
    add_background(scene, regs, p.ram.data(), p.ram.size());
    gpu.set_memory(p.ram, {});
    gpu.invalidate_range(0, 8u << 20);
    gpu.set_palette(regs + 0x1000 / 4, PaletteFormat(regs[0x108 / 4] & 3));
    FogSettings fog{};
    describe_fog(regs, fog);
    if (!gpu.render(target, scene, float(regs[0x11c / 4] & 255) / 255.f, fog, 1.f, {}))
        return false;
    int x = 0, y = 0;
    SDL_GetWindowSizeInPixels(w, &x, &y);
    if (x <= 0 || y <= 0)
        return true;
    if (!gpu.begin_present(x, y))
        return false;
    gpu.present_image(&target, nullptr, 640, 480, {}, true);
    return gpu.end_present(false);
}
}  // namespace

int run_window(bool window, unsigned volume, const std::function<int(OutputSink&)>& run) {
    if (!window) {
        OutputBridge audio(false, volume);
        return run(audio);
    }
    Video video;
    auto flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (SDL_getenv("DREAM_LAN_HIDDEN"))
        flags |= SDL_WINDOW_HIDDEN;
    video.window = SDL_CreateWindow("Metal Slug 6 - LAN", 960, 720, flags);
    if (!video.window)
        throw std::runtime_error(SDL_GetError());
    dx11::Renderer gpu;
    dx11::Target target;
    DisplayList list;
    if (!gpu.create(video.window, false, false) || !gpu.resize_target(target, 640, 480))
        throw std::runtime_error(gpu.error());
    OutputBridge bridge(true, volume);
    int result = 1;
    std::exception_ptr error;
    Picture current;
    unsigned shown = 0;
    std::jthread guest([&] {
        try {
            result = run(bridge);
        } catch (...) {
            error = std::current_exception();
        }
        bridge.done = true;
    });
    try {
        while (!bridge.done) {
            inputs(bridge, video.window);
            if (!bridge.take(current)) {
                SDL_Delay(1);
                continue;
            }
            if (!render_frame(current, video.window, gpu, target, list))
                throw std::runtime_error(gpu.error());
            ++shown;
        }
    } catch (...) {
        bridge.closing = true;
        throw;
    }
    guest.join();
    std::fprintf(stderr, "AV published=%u preview=%u replaced=%u shown=%u\n", bridge.published,
                 bridge.previews, bridge.replaced, shown);
    if (error)
        std::rethrow_exception(error);
    return result;
}
}  // namespace dream::netplay
