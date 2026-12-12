#pragma once

#ifdef DREAM_WITH_RENDERER

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>

namespace dream::render::vk {
void sleep_precise_ns(std::uint64_t ns) noexcept;
}

namespace dream::boot {

struct Live;
class VideoQueue;
class Patches;
class ArcadeSettings;

struct WindowRunState {
    std::atomic<bool> close_requested{false};
    std::atomic<bool> paused{false};
    std::chrono::steady_clock::time_point pacing_start{};
};

enum class WindowExit { GuestStopped, Closed, Restart, RestartRenderer, Failed };

// Runs on the SDL event thread. The guest callback returns whether reset discards queued video.
WindowExit run_window(Live& live, VideoQueue& video, Patches& patches, ArcadeSettings* arcade,
                      WindowRunState& state, const std::function<bool()>& run_guest);

}  // namespace dream::boot

#endif
