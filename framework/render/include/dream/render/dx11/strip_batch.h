#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "dream/render/display_list.h"
#include "dream/render/submission.h"

namespace dream::render::dx11 {

struct DrawItem {
    const Polygon* polygon;
    float depth;
    bool translucent, punch_through;
};

struct TileOrigin {
    std::uint16_t x, y;
};

struct StripBinding {
    // The SRV, not a guest texture address. Only ordinary packed tiles provide one.
    const void* page = nullptr;
    TileOrigin origin{};
    bool isolated = false;
};

struct StripRun {
    std::size_t begin, end;
    std::uint32_t start, count;
    bool per_vertex_tile;
};

// Consume the existing DX11 draw order. Runs are sparse: singletons still use Draw.
// No game-specific metadata is needed once the caller has isolated per-draw effects.
struct StripBatch {
    std::vector<StripRun> runs;
    std::vector<std::uint32_t> indices;
    std::vector<TileOrigin> origins;

    static bool compatible(const DrawItem& a, const DrawItem& b) {
        const auto& p = *a.polygon;
        const auto& q = *b.polygon;
        return a.translucent == b.translucent && a.punch_through == b.punch_through &&
               p.pcw == q.pcw && p.isp == q.isp && p.tsp == q.tsp && p.tsp1 == q.tsp1 &&
               p.tcw1 == q.tcw1 && p.tile_clip == q.tile_clip && p.clip_x0 == q.clip_x0 &&
               p.clip_y0 == q.clip_y0 && p.clip_x1 == q.clip_x1 && p.clip_y1 == q.clip_y1;
    }

    void clear() {
        runs.clear();
        indices.clear();
        origins.clear();
    }

    template <class Resolve>
    void plan(std::span<const DrawItem> items, std::size_t vertex_count, BatchMode mode,
              Resolve resolve) {
        clear();
        if (mode == BatchMode::Off || items.size() < 2)
            return;

        // Each decoded strip owns a separate contiguous vertex range. A cut resets strip
        // winding even after an odd number of vertices or a noncontiguous depth sort.
        constexpr auto cut = std::numeric_limits<std::uint32_t>::max();
        std::size_t first = 0;
        StripBinding head{};
        for (std::size_t i = 0; i < items.size(); ++i) {
            const auto& p = *items[i].polygon;
            if (p.count < 3 || p.first > vertex_count || p.count > vertex_count - p.first) {
                clear();
                return;
            }
            const auto binding = resolve(p);
            const bool same_page =
                mode == BatchMode::Atlas && head.page && head.page == binding.page;
            if (i == 0 || binding.isolated || head.isolated || head.page != binding.page ||
                !compatible(items[first], items[i]) ||
                (!same_page && items[first].polygon->tcw != p.tcw)) {
                first = i;
                head = binding;
                continue;
            }
            if (i == first + 1) {
                const auto& q = *items[first].polygon;
                runs.push_back({first, i, static_cast<std::uint32_t>(indices.size()), 0, false});
                append_strip(q);
            }
            auto& run = runs.back();
            if (p.tcw != items[first].polygon->tcw && !run.per_vertex_tile) {
                // Earlier members used the head's tile. Allocate the second vertex stream
                // only when one draw really spans different atlas entries.
                if (origins.empty())
                    origins.resize(vertex_count);
                for (auto j = first; j < i; ++j) set_origin(*items[j].polygon, head.origin);
                run.per_vertex_tile = true;
            }
            if (run.per_vertex_tile)
                set_origin(p, binding.origin);
            indices.push_back(cut);
            append_strip(p);
            run.end = i + 1;
            run.count = static_cast<std::uint32_t>(indices.size() - run.start);
        }
    }

private:
    void append_strip(const Polygon& p) {
        for (std::uint32_t i = 0; i < p.count; ++i) indices.push_back(p.first + i);
    }
    void set_origin(const Polygon& p, TileOrigin origin) {
        std::fill_n(origins.begin() + p.first, p.count, origin);
    }
};

}  // namespace dream::render::dx11
