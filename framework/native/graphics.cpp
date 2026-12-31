#include "native/graphics.h"

#include <algorithm>
#include <numeric>
#include <stdexcept>

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/pvr/draw_trace.h"

namespace dream::native::sdk {

namespace {
using pvr::DrawTrace;

void trace_request(DrawTrace& trace, std::uint32_t site, const GraphicsRequest& request,
                   std::span<const Vertex> vertices) noexcept {
    static_assert(sizeof(Vertex) == 7 * sizeof(std::uint32_t));
    const auto kind = static_cast<std::uint32_t>(request.index());
    std::visit(
        [&](const auto& arg) {
            using T = std::remove_cvref_t<decltype(arg)>;
            const auto caller = arg.caller_return;
            if constexpr (std::is_same_v<T, Draw>)
                trace.bytes(DrawTrace::Request,
                            {site, kind, caller, static_cast<unsigned>(arg.format), arg.count,
                             arg.vertices, arg.flags},
                            std::as_bytes(vertices));
            else if constexpr (std::is_same_v<T, Begin>)
                trace.event(DrawTrace::Request,
                            {site, kind, caller, static_cast<unsigned>(arg.format), arg.flags});
            else if constexpr (std::is_same_v<T, Texture>)
                trace.event(DrawTrace::Request, {site, kind, caller, arg.number});
            else if constexpr (std::is_same_v<T, Palette>)
                trace.event(DrawTrace::Request, {site, kind, caller, arg.bank});
            else if constexpr (std::is_same_v<T, RenderState>)
                trace.event(DrawTrace::Request, {site, kind, caller, arg.key, arg.value});
            else if constexpr (std::is_same_v<T, Upload>)
                trace.event(DrawTrace::Request,
                            {site, kind, caller, arg.source, arg.destination, arg.bytes});
            else
                trace.event(DrawTrace::Request, {site, kind, caller});
        },
        request);
}
}  // namespace

std::uint64_t GraphicsStats::requests() const noexcept {
    return std::accumulate(outcomes.begin(), outcomes.end(), std::uint64_t{0});
}

GraphicsRecorder::GraphicsRecorder(std::span<const std::uint32_t> sites, GraphicsLimits limits)
    : limits_(limits) {
    stats_.reserve(sites.size());
    for (const auto site : sites) stats_.push_back({site});
    std::ranges::sort(stats_, {}, &GraphicsStats::site);
    if (std::ranges::adjacent_find(stats_, {}, &GraphicsStats::site) != stats_.end())
        throw std::invalid_argument("duplicate graphics site");
    if (!stats_.empty() && limits_.requests) {
        records_.reserve(limits_.requests);
        vertices_.reserve(limits_.vertices);
    }
}

void GraphicsRecorder::clear_records() noexcept {
    if (pending_)
        return;
    records_.clear();
    vertices_.clear();
    incomplete_ = false;
}

void GraphicsRecorder::reset() noexcept {
    if (pending_)
        return;
    clear_records();
    totals_ = {};
    for (auto& entry : stats_) entry.outcomes.fill(0);
}

void GraphicsRecorder::snapshot(Memory& memory, GraphicsRecord& record, const Draw& draw) noexcept {
    if (!limits_.vertices || !draw.count)
        return;
    const auto first = vertices_.size();
    if (draw.count > limits_.per_draw || draw.count > limits_.vertices - first) {
        record.capture = VertexCapture::Limit;
        ++totals_.limited_draws;
        incomplete_ = true;
        return;
    }
    auto* dc = dynamic_cast<mem::DcMemory*>(&memory);
    for (std::uint32_t i = 0; i < draw.count; ++i) {
        Vertex vertex{};
        if (!dc || !read_vertex(*dc, draw, i, vertex)) {
            vertices_.resize(first);
            record.capture = VertexCapture::Invalid;
            ++totals_.invalid_draws;
            incomplete_ = true;
            return;
        }
        vertices_.push_back(vertex);
    }
    record.capture = VertexCapture::Complete;
    record.first_vertex = first;
    record.vertex_count = draw.count;
}

GraphicsRecorder::Pending GraphicsRecorder::capture(std::uint32_t site, Memory& memory,
                                                    const GraphicsRequest& request) noexcept {
    if (DrawTrace::paused())
        return {};
    const auto entry = std::ranges::lower_bound(stats_, site, {}, &GraphicsStats::site);
    if (entry == stats_.end() || entry->site != site) {
        ++totals_.unregistered;
        if (auto* trace = DrawTrace::current()) {
            const auto kind = static_cast<std::uint32_t>(request.index());
            const auto caller = std::visit([](const auto& r) { return r.caller_return; }, request);
            trace->event(DrawTrace::Gap, {site, kind, caller});
        }
        return {};
    }
    ++totals_.by_kind[request.index()];
    ++pending_;
    Pending pending{this, &*entry};
    if (records_.size() == limits_.requests) {
        if (auto* trace = DrawTrace::current())
            trace->event(DrawTrace::Gap, {site});
        if (!limits_.requests)
            return pending;
        ++totals_.dropped;
        incomplete_ = true;
        return pending;
    }
    records_.push_back({site, request});
    pending.record = &records_.back();
    if (const auto* draw = std::get_if<Draw>(&request))
        snapshot(memory, *pending.record, *draw);
    if (auto* trace = DrawTrace::current())
        trace_request(
            *trace, site, request,
            vertices().subspan(pending.record->first_vertex, pending.record->vertex_count));
    return pending;
}

void GraphicsRecorder::Pending::finish(GraphicsOutcome outcome) const noexcept {
    if (!owner)
        return;
    ++stats->outcomes[static_cast<std::size_t>(outcome)];
    if (record) {
        record->outcome = outcome;
        if (auto* trace = DrawTrace::current())
            trace->event(DrawTrace::Outcome, {static_cast<unsigned>(outcome)});
    }
    --owner->pending_;
}

GraphicsOutcome GraphicsRecorder::fallback(ninja::Fallback reason) noexcept {
    using enum ninja::Fallback;
    switch (reason) {
        case Disabled:
            return GraphicsOutcome::Disabled;
        case Arguments:
            return GraphicsOutcome::Arguments;
        case Budget:
            return GraphicsOutcome::Budget;
        case Source:
            return GraphicsOutcome::Source;
        case Destination:
            return GraphicsOutcome::Destination;
        case Tracing:
            return GraphicsOutcome::Tracing;
        default:
            return GraphicsOutcome::Declined;
    }
}

void record_graphics(std::uint32_t site, Memory& memory, const GraphicsRequest& request) noexcept {
    if (auto* recorder = graphics_recorder())
        recorder->capture(site, memory, request).finish(GraphicsOutcome::Observed);
    if (observing_graphics())
        observe_graphics(request);
}

}  // namespace dream::native::sdk
