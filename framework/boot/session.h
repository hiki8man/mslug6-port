#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "aw/aw_machine.h"
#ifdef DREAM_WITH_RENDERER
#include "dream/render/window.h"

#include "session/lobby.h"
#endif

namespace dream::boot {

// Only state that survives a software reset belongs here. Each boot gets fresh
// guest hardware bindings, video queues, diagnostics and renderer targets.
struct BootSession {
    std::unique_ptr<dream::aw::Machine> atomiswave;
    std::optional<std::uint32_t> rtc_seconds;
    std::uint64_t prior_frames = 0;
    std::uint64_t prior_cycles = 0;
    bool restart = false;
    // A slot load or a host restart ends a linear input recording. Keep
    // this flag across P2P too, even when the offline clock is reset.
    bool recording_finished = false;
#ifdef DREAM_WITH_RENDERER
    dream::render::Window window;
    OpenLobby open_lobby;
    StartMatch start_match;

    LobbyExit visit(Live& live, const std::string& config) {
        if (!open_lobby)
            return LobbyExit::Resume;
        StartMatch pending;
        const auto choice = open_lobby(live, config, pending);
        if (choice != LobbyExit::Start)
            return choice;
        if (!pending)
            return LobbyExit::Resume;
        start_match = std::move(pending);
        return choice;
    }

    // A room starts from fresh guest hardware. Preserve host window preferences
    // across the transition, but do not inherit the last offline reset epoch.
    void leave_offline() {
        atomiswave.reset();
        rtc_seconds.reset();
        prior_frames = prior_cycles = 0;
    }
    std::optional<bool> show_fps;
    std::optional<dream::render::Backend> renderer_override;
    bool renderer_options_loaded = false;
    unsigned screenshots = 0;
    unsigned captures = 0;
#endif
};

}  // namespace dream::boot
