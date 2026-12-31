#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include "dream/runtime/pvr/draw_trace.h"

#include "video/ninja_batch.h"

namespace dream::boot {

// Simulation-thread only. All observations are borrowed for one event. Only
// the immutable copy returned by take() may cross into the video queue.
class NinjaMatcher {
public:
    NinjaMatcher() noexcept;
    ~NinjaMatcher();
    NinjaMatcher(const NinjaMatcher&) = delete;
    NinjaMatcher& operator=(const NinjaMatcher&) = delete;

    void event(pvr::DrawTrace::Event tag, std::span<const std::uint32_t> metadata,
               std::span<const std::byte> payload) noexcept;
    std::shared_ptr<const NinjaBatch> take() noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
    std::shared_ptr<const NinjaBatch> ready_;
    std::uint64_t serial_ = 0;
};

}  // namespace dream::boot
