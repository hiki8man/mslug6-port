#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "native/ninja.h"
#include "native/sdk.h"

namespace dream::native::sdk {

// A site is an adapter-defined identifier, independent of the caller's PR.
// Observation alone never counts as a native attempt.
enum class GraphicsOutcome : std::uint8_t {
    Observed,
    Hit,
    Declined,
    Disabled,
    Arguments,
    Budget,
    Source,
    Destination,
    Tracing,
    Count
};

struct GraphicsStats {
    std::uint32_t site;
    std::array<std::uint64_t, static_cast<std::size_t>(GraphicsOutcome::Count)> outcomes{};
    std::uint64_t count(GraphicsOutcome outcome) const noexcept {
        const auto index = static_cast<std::size_t>(outcome);
        return index < outcomes.size() ? outcomes[index] : 0;
    }
    std::uint64_t requests() const noexcept;
    std::uint64_t attempts() const noexcept {
        return requests() - count(GraphicsOutcome::Observed);
    }
    std::uint64_t hits() const noexcept { return count(GraphicsOutcome::Hit); }
};

struct GraphicsLimits {
    std::size_t requests = 4096;  // zero selects counters only
    std::size_t vertices = 0;     // opt in to raw snapshots
    std::size_t per_draw = 4096;
};

enum class VertexCapture : std::uint8_t { None, Complete, Invalid, Limit };

struct GraphicsRecord {
    std::uint32_t site;
    GraphicsRequest request;
    GraphicsOutcome outcome = GraphicsOutcome::Observed;
    VertexCapture capture = VertexCapture::None;
    std::size_t first_vertex = 0;
    std::size_t vertex_count = 0;
};

struct GraphicsTotals {
    // Indexed by GraphicsRequest::index(), including requests beyond the buffer.
    std::array<std::uint64_t, std::variant_size_v<GraphicsRequest>> by_kind{};
    std::uint64_t unregistered = 0;
    std::uint64_t dropped = 0;
    std::uint64_t invalid_draws = 0;
    std::uint64_t limited_draws = 0;
};

// Construct before installing an Observe scope. Only the simulation thread
// uses the recorder. No capture allocates, calls a guest load or keeps a
// pointer to guest data. Read or clear spans between requests.
class GraphicsRecorder {
public:
    explicit GraphicsRecorder(std::span<const std::uint32_t> sites, GraphicsLimits limits = {});
    GraphicsRecorder(const GraphicsRecorder&) = delete;
    GraphicsRecorder& operator=(const GraphicsRecorder&) = delete;

    std::span<const GraphicsRecord> records() const noexcept { return records_; }
    std::span<const Vertex> vertices() const noexcept { return vertices_; }
    std::span<const GraphicsStats> stats() const noexcept { return stats_; }
    const GraphicsTotals& totals() const noexcept { return totals_; }
    bool incomplete() const noexcept { return incomplete_; }
    void clear_records() noexcept;
    void reset() noexcept;

private:
    struct Pending {
        GraphicsRecorder* owner = nullptr;
        GraphicsStats* stats = nullptr;
        GraphicsRecord* record = nullptr;
        void finish(GraphicsOutcome outcome) const noexcept;
    };
    Pending capture(std::uint32_t site, Memory& memory, const GraphicsRequest& request) noexcept;
    void snapshot(Memory& memory, GraphicsRecord& record, const Draw& draw) noexcept;
    static GraphicsOutcome fallback(ninja::Fallback reason) noexcept;

    friend void record_graphics(std::uint32_t, Memory&, const GraphicsRequest&) noexcept;
    template <class Handler>
    friend bool try_graphics(std::uint32_t, Memory&, const GraphicsRequest&, Handler&&) noexcept;

    GraphicsLimits limits_;
    GraphicsTotals totals_{};
    std::vector<GraphicsStats> stats_;
    std::vector<GraphicsRecord> records_;
    std::vector<Vertex> vertices_;
    std::size_t pending_ = 0;
    bool incomplete_ = false;
};

// Use once at the original entry for a request with no native replacement.
void record_graphics(std::uint32_t site, Memory& memory, const GraphicsRequest& request) noexcept;

// For a whole-entry hook, capture inputs before it can overwrite them. A false
// result goes straight back to the existing AOT fallback. The handler receives
// nullptr when no site counter is installed, like sdk::measure.
template <class Handler>
bool try_graphics(std::uint32_t site, Memory& memory, const GraphicsRequest& request,
                  Handler&& handler) noexcept {
    auto* recorder = graphics_recorder();
    if (!recorder) {
        if (observing_graphics())
            observe_graphics(request);
        return handler(nullptr);
    }
    auto pending = recorder->capture(site, memory, request);
    observe_graphics(request);
    ninja::Fallback reason = ninja::Fallback::None;
    const bool hit = handler(pending.stats ? &reason : nullptr);
    pending.finish(hit ? GraphicsOutcome::Hit : GraphicsRecorder::fallback(reason));
    return hit;
}

}  // namespace dream::native::sdk
