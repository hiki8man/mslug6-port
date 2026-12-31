#include "native/ninja/draw3d.h"

#include <array>
#include <bit>
#include <cstring>

#include "native/ninja/draw_internal.h"
#include "native/ninja/projection.h"

namespace dream::native::ninja {
namespace {

using detail::words;
using mem::DcMemory;

struct Region {
    unsigned address, size;
    bool touches(Region other) const noexcept {
        const auto a = address & (DcMemory::kRamSize - 1);
        const auto b = other.address & (DcMemory::kRamSize - 1);
        return a < b + other.size && b < a + size;
    }
};

constexpr unsigned width(Strip format) noexcept {
    return format == Strip::Polygon ? 4 : format == Strip::TextureEx ? 6 : 7;
}

// Both vertex paths use pair stores. Ex writes the current FR7 even though it has
// no offset colour. Polygon skips the UV pair and stores FR4/5 in the last pair.
void emit_projected(sh4::Ctx& c, DcMemory& dc, const detail::Projection& p,
                    const timing::Path& path, unsigned queue) noexcept {
    const unsigned fields = p.stride / 4;
    for (unsigned i = 0; i < p.count; ++i) {
        const bool last = i + 1 == p.count;
        c.fr[0] = std::bit_cast<float>(last ? detail::kEnd : detail::kContinue);
        for (unsigned j = 0; j < fields; ++j)
            c.fr[fields - j] = std::bit_cast<float>(p.words[i][j]);
        c.cycles += std::uint64_t{path[7]} + (last ? path[8] : 0);
        const auto dst = queue + i * 32;
        for (unsigned j = fields == 4 ? 4 : 6;; j -= 2) {
            const auto addr = dst + (fields == 4 && j == 4 ? 24 : 4 * j);
            dc.sq_write32(addr, std::bit_cast<unsigned>(c.fr[j]));
            dc.sq_write32(addr + 4, std::bit_cast<unsigned>(c.fr[j + 1]));
            if (!j)
                break;
        }
        dc.sq_flush(dst);
        c.cycles += path[last ? 10 : 9];
    }
}

Fallback submit_projected(sh4::Ctx& c, Memory& m, const timing::Path& path, const DrawCalls& calls,
                          const timing::Path& projection, ProjectedBindings b,
                          Strip format) noexcept {
    if (!sdk::enabled(sdk::Module::Ninja))
        return Fallback::Disabled;
    const auto count = c.r[5];
    if (path.size() != 13 || calls.color.size() != 9 || format > Strip::TextureHEx || count < 3 ||
        count > detail::Projection::capacity)
        return Fallback::Arguments;
    auto* dc = detail::checked_memory(m);
    if (!dc)
        return Fallback::Tracing;
    const auto v = b.draw.vertex;
    const unsigned sp = c.r[15];
    const bool alpha = c.r[6] != 0;
    const bool polygon = format == Strip::Polygon;
    const unsigned offset = alpha ? 8 : 0;
    const unsigned bytes = count * width(format) * 4;
    if (!words(m, b.screen, 0x74) || !words(m, b.markers, 8) || !words(m, v.context) ||
        !words(m, v.lists) || !words(m, v.active) || !words(m, b.draw.control) ||
        !words(m, sp - 28, 28) || !words(m, c.r[4], bytes))
        return Fallback::Source;
    const auto lists = m.read32(v.lists);
    const auto header = m.read32(v.context);
    const auto scratch = m.read32(b.screen + 0x70);
    if (!words(m, lists, offset + 4) || !words(m, header, 28) || !words(m, scratch, bytes) ||
        m.read32(b.markers) != detail::kContinue || m.read32(b.markers + 4) != detail::kEnd)
        return Fallback::Destination;
    const auto cursor = lists + offset;
    const auto queue = m.read32(cursor);
    const unsigned mode =
        (alpha ? 0x02100000u : 0x00080000u) | (polygon                      ? 2u
                                               : format == Strip::TextureEx ? 10u
                                                                            : 14u);
    const auto color = detail::select_color(calls.color, m.read32(b.draw.control), mode);
    const unsigned header_cost = polygon ? (alpha ? calls.solid_alpha : calls.solid)
                                         : (alpha ? calls.texture_alpha : calls.texture);
    if (!header_cost || !calls.end)
        return Fallback::Arguments;
    const auto before_color = std::uint64_t{path[1]} + path[alpha ? 3 : 2];
    const auto before_header = std::uint64_t{alpha ? path[4] : 0u} + path[5];
    const auto fixed = path[0] + before_color + color.cycles + before_header + header_cost +
                       path[6] + detail::vertex_cycles(count, path[7], path[8], path[9]) +
                       path[10] + path[11] + calls.end + path[12];
    if (!path.fits(c, fixed))
        return Fallback::Budget;

    // Never commit part of a strip. Aliases through alternate RAM segments or
    // through an SQ mapping could invalidate the staged projection or stack.
    const Region reads[] = {{c.r[4], bytes}, {b.screen, 0x74}, {b.markers, 8},
                            {v.context, 4},  {v.lists, 4},     {b.draw.control, 4}};
    const Region writes[] = {
        {sp - 28, 28}, {scratch, bytes}, {header, 28}, {cursor, 4}, {v.active, 4}};
    for (const auto& dest : writes) {
        for (const auto& src : reads)
            if (dest.touches(src))
                return Fallback::Destination;
        for (const auto& other : writes)
            if (&dest != &other && dest.touches(other))
                return Fallback::Destination;
    }
    std::array<std::uint32_t, detail::Projection::capacity + 1> offsets;
    if (!dc->sq_maps_to_ram(queue, count + 1, offsets))
        return Fallback::Destination;
    for (unsigned i = 0; i <= count; ++i) {
        const Region burst{offsets[i], 32};
        for (const auto& dest : writes)
            if (burst.touches(dest))
                return Fallback::Destination;
        for (const auto& src : reads)
            if (burst.touches(src))
                return Fallback::Destination;
    }
    detail::Projection p;
    const auto status =
        detail::prepare_projection(p, c, m, projection, format, b.screen, scratch, sp - 20);
    if (status != Fallback::None)
        return status;
    if (!path.fits(c, fixed + p.cycles))
        return Fallback::Budget;

    for (unsigned i = 0; i < 4; ++i) m.write32(c.r[15] -= 4, c.r[11 - i]);
    m.write32(c.r[15] -= 4, c.pr);
    const auto saved8 = c.r[8], saved11 = c.r[11];
    c.r[8] = c.r[6];
    c.r[11] = count;
    c.cycles += path[0];
    detail::apply_projection(c, m, p);
    trace_3d_result(c, m, b, format);
    c.cycles += before_color;
    c.r[4] = mode;
    detail::apply_color(c, m, color, v.context, b.draw.control, header);
    c.cycles += before_header;
    pvr::DrawTrace::Strip strip(dc->ram(), queue, count + 1);
    detail::emit_header(c, *dc, v, !polygon, alpha, header, queue, header_cost);
    c.cycles += path[6];
    emit_projected(c, *dc, p, path, queue + 32);
    strip.finish();
    c.r[0] = b.markers + 4;
    c.r[1] = c.r[4] = queue + 32 * (count + 1);
    c.r[5] = 0;
    c.t = 1;
    c.pc = b.final_call;
    c.cycles += path[11];
    detail::close_list(c, m, v.active, cursor, calls.end);
    c.r[15] = sp;
    c.r[8] = saved8;
    c.r[11] = saved11;
    c.cycles += path[12];
    return Fallback::None;
}

}  // namespace

void trace_3d_entry(const sh4::Ctx& c, Memory& m, ProjectedBindings b) noexcept {
    detail::trace_destination(m, b.draw.vertex.lists, c.r[6] ? 8u : 0u, 1 + c.r[5]);
}

void trace_3d_result(const sh4::Ctx& c, Memory& m, ProjectedBindings b, Strip format) noexcept {
    auto* trace = pvr::DrawTrace::current();
    if (!trace)
        return;
    if (trace->kamui()) {
        // No output on full rejection. Revoke the cursor even if the
        // projection scratch buffer or the binding is no longer valid.
        if (c.r[0] == 0xffffffffu)
            trace->cancel_destination();
        if (!trace->ninja())
            return;
    }
    const auto cell = b.draw.vertex.lists;
    auto* dc = detail::checked_memory(m);
    if (!dc || !words(m, cell) || !words(m, b.screen, 0x74) || format > Strip::TextureHEx)
        return;
    const auto peek = [dc](unsigned addr) {
        unsigned value;
        std::memcpy(&value, dc->ram() + (addr & (DcMemory::kRamSize - 1)), 4);
        return value;
    };
    const auto lists = peek(cell);
    const unsigned offset = c.r[8] ? 8 : 0;
    if (!words(m, lists, offset + 4))
        return;
    const auto queue = peek(lists + offset);
    const auto count = c.r[11];
    if (c.r[0] == 0xffffffffu) {
        trace->event(pvr::DrawTrace::Projected, {queue, count, 2});
        return;
    }
    const auto scratch = peek(b.screen + 0x70);
    const auto fields = width(format);
    if (c.r[0] > 1 || count > detail::Projection::capacity ||
        !words(m, scratch, count * fields * 4))
        return;
    std::array<std::uint32_t, 7 * detail::Projection::capacity> data;
    for (unsigned i = 0; i < count; ++i) {
        const auto at = [&, i](unsigned j) {
            return peek(scratch + 4 * ((i + 1) * fields - 1 - j));
        };
        auto* dst = data.data() + 7 * i;
        dst[0] = at(0);
        dst[1] = at(1);
        dst[2] = at(2);
        dst[3] = fields > 4 ? at(3) : 0;
        dst[4] = fields > 4 ? at(4) : 0;
        dst[5] = at(fields == 4 ? 3 : 5);
        dst[6] = fields == 7 ? at(6) : 0;
    }
    trace->event(pvr::DrawTrace::Projected, {queue, count, c.r[0]}, {data.data(), 7 * count});
}

bool draw_3d(sh4::Ctx& c, Memory& m, const timing::Path& path, const DrawCalls& calls,
             const timing::Path& projection, ProjectedBindings b, Strip format,
             Fallback* reason) noexcept {
    trace_3d_entry(c, m, b);
    return detail::finish(reason, submit_projected(c, m, path, calls, projection, b, format));
}
}  // namespace dream::native::ninja
