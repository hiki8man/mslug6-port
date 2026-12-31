#include "native/ninja.h"

#include "dream/runtime/pvr/host_draw.h"

#include "native/ninja/draw_internal.h"
#include "native/sdk.h"

namespace dream::native::ninja {
namespace {

template <unsigned Words>
Fallback submit(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept {
    constexpr unsigned stride = Words * 4;
    if (!sdk::enabled(sdk::Module::Ninja))
        return Fallback::Disabled;
    const unsigned vertices = c.r[1];
    if (!detail::valid_strip_count(vertices) || c.r[3] != detail::kContinue)
        return Fallback::Arguments;
    // The final block includes its stores in the original finalizer call's charge.
    // Reserve it once, leaving the actual charge to the translated tail.
    if (path.size() != 4)
        return Fallback::Arguments;
    const std::uint64_t load = path[0], taken = path[1], store = path[2], tail = path[3];
    const auto budget = detail::vertex_cycles(vertices, load, taken, store) + tail;
    if (!path.fits(c, budget))
        return Fallback::Budget;
    auto* dc = dynamic_cast<mem::DcMemory*>(&m);
    if (!dc)
        return Fallback::Destination;
    if (m.journaling || dc->tracing_writes())
        return Fallback::Tracing;
    if ((c.r[2] & 3u) || !m.stable_poll_address(c.r[2], vertices * stride))
        return Fallback::Source;
    const auto first = c.r[0] - (Words == 7 ? 32u : 28u);
#if defined(_M_X64) || defined(__x86_64__)
    // An event may have split the outer draw. Recheck the remaining
    // budget at the loop entry and leave its translated finalizer intact.
    if (auto* host = pvr::HostDraw::current()) {
        mem::DcMemory::SqRun run;
        if (dc->probe_sq_run(first, vertices, run) &&
            !detail::overlaps_ram(run.offset, vertices * 32, c.r[2], vertices * stride)) {
            auto sq = dc->store_queues();
            const auto* src = dc->ram() + (c.r[2] & (mem::DcMemory::kRamSize - 1));
            const detail::VertexTail saved(src, stride, vertices);
            if (host->submit_vertices(*dc, run.offset, first, sq, src, stride, vertices, 0,
                                      false)) {
                saved.commit(*dc, run, sq, first, stride, vertices);
                c.r[0] = first + 32 * (vertices - 1);
                c.r[1] = 0;
                c.r[2] += vertices * stride;
                c.r[3] = detail::kEnd;
                std::memcpy(c.r + 4, saved.data + stride, stride);
                c.t = 1;
                c.cycles += budget - tail;
                return Fallback::None;
            }
        }
    }
#endif
    if (!dc->sq_maps_to_ram(first, vertices))
        return Fallback::Destination;

    detail::emit_vertices<Words>(c, *dc, first, vertices, load, taken, store);
    return Fallback::None;
}

}  // namespace

bool texture_ex_quad(sh4::Ctx& c, Memory& m, const timing::Path& path, Fallback* reason) noexcept {
    return detail::finish(reason, submit<6>(c, m, path));
}

bool texture_hex_quad(sh4::Ctx& c, Memory& m, const timing::Path& path, Fallback* reason) noexcept {
    return detail::finish(reason, submit<7>(c, m, path));
}

bool polygon_strip(sh4::Ctx& c, Memory& m, const timing::Path& path, Fallback* reason) noexcept {
    return detail::finish(reason, submit<4>(c, m, path));
}

}  // namespace dream::native::ninja
