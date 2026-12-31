#pragma once

#include <memory>
#include <span>

#include "dream/render/submission.h"

#include "video/ninja_batch.h"

namespace dream::boot {

NinjaMode ninja_mode(render::Submission fallback = render::Submission::TA) noexcept;

// Scoped on the simulation thread, never the window thread. The callback
// observes only the existing PVR traffic and does not modify guest state.
class NinjaCapture {
public:
    explicit NinjaCapture(NinjaMode mode) noexcept;
    ~NinjaCapture();
    NinjaCapture(const NinjaCapture&) = delete;
    NinjaCapture& operator=(const NinjaCapture&) = delete;

    // Only from the synchronous PVR render callback, before copying the stream.
    static std::shared_ptr<const NinjaBatch> take(std::span<const std::uint32_t> stream) noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace dream::boot
