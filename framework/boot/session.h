#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "aw/aw_machine.h"
#ifdef DREAM_WITH_RENDERER
#include "dream/render/window.h"

#include "boot/lobby.h"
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
#ifdef DREAM_WITH_RENDERER
    dream::render::Window window;
    StartMatch start_match;
    std::optional<bool> show_fps;
    std::optional<dream::render::Backend> renderer_override;
    bool renderer_options_loaded = false;
    unsigned screenshots = 0;
    unsigned captures = 0;
#endif
};

}  // namespace dream::boot
