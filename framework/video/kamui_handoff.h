#pragma once

#include <memory>
#include <span>

#include "dream/runtime/pvr/draw_trace.h"

#include "video/ninja_batch.h"

namespace dream::boot {

// Simulation-thread producer. No borrowed RAM or command buffer survives a callback.
class KamuiHandoff {
public:
    KamuiHandoff() noexcept;
    ~KamuiHandoff();
    std::shared_ptr<const NinjaBatch> event(pvr::DrawTrace& trace, pvr::DrawTrace::Event tag,
                                            std::span<const std::uint32_t> fields,
                                            std::span<const std::byte> bytes) noexcept;

private:
    struct State;
    struct Preview;
    std::unique_ptr<State> state_;
    std::unique_ptr<Preview> preview_;
    std::uint64_t serial_ = 0;
    // Count successful submissions across both forward and preview timelines.
    struct Totals {
        unsigned long long runs = 0, vertices = 0, packed = 0;
    } totals_;
};

}  // namespace dream::boot
