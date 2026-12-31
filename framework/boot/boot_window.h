#pragma once

#ifdef DREAM_WITH_RENDERER

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>

#include "session/lobby.h"

namespace dream::boot {

struct Live;
class VideoQueue;
class SlotStore;
class Patches;
class ArcadeSettings;

struct WindowRunState {
    std::atomic<bool> close_requested{false};
    std::atomic<bool> paused{false};
    std::atomic<bool> guest_paused{false};
    std::chrono::steady_clock::time_point pacing_start{};
};

enum class WindowExit { GuestStopped, Closed, Restart, RestartRenderer, Lobby, Failed };

// Runs on the SDL event thread. The guest callback returns whether reset discards queued video.
WindowExit run_window(Live& live, VideoQueue& video, SlotStore& slots, Patches& patches,
                      ArcadeSettings* arcade, WindowRunState& state,
                      const std::function<bool()>& run_guest,
                      const std::function<LobbyExit()>& open_lobby);

}  // namespace dream::boot

#endif
