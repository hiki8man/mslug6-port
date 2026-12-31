#include "native/ninja/draw.h"

#include <algorithm>
#include <array>

#if defined(_M_X64) || defined(__x86_64__)
#include "dream/runtime/pvr/host_draw.h"
#endif

#include "native/ninja/draw_internal.h"

namespace dream::native::ninja {
namespace {

using detail::finish;
using detail::overlaps_ram;
using detail::words;
using mem::DcMemory;

#if defined(_M_X64) || defined(__x86_64__)
// Only whole, uninterrupted draws can publish their final SQ state at once.
// Every vertex overwrites the same lanes in its bank. The header changes no
// lanes retained by a later vertex, so only the last two inputs are needed.
bool submit_host(pvr::HostDraw& host, sh4::Ctx& c, DcMemory& dc, const DcMemory::SqRun& run,
                 unsigned queue, unsigned header, bool alpha, unsigned input, unsigned stride,
                 unsigned count) noexcept {
    auto sq = dc.store_queues();
    const bool polygon = stride == 16;
    const std::array<std::uint32_t, 4> material{
        dc.read32(header), dc.read32(header + 4),
        detail::header_shading(dc.read32(header + 8), alpha),
        polygon ? sq[(queue >> 5) & 1][3] : dc.read32(header + 12)};
    const auto* src = dc.ram() + (input & (DcMemory::kRamSize - 1));
    const detail::VertexTail tail(src, stride, count);
    if (!host.submit(dc, run.offset, queue, material, sq, src, stride, count))
        return false;

    tail.commit(dc, run, sq, queue + 32, stride, count);
    c.r[0] = queue + 32 * count;
    c.r[1] = 0;
    c.r[2] = input + stride * count;
    c.r[3] = detail::kEnd;
    std::memcpy(c.r + 4, tail.data + stride, stride);
    c.t = 1;
    return true;
}
#endif

// A whole TextureEx/HEx call fits in one preflight batch for the common
// triangles and quads. Build its host strip once before the first guest
// write. The same immutable packets can feed both the listener and the
// queue writer when none of the writes can modify a subsequent input.
constexpr unsigned kBatch = 16;
using Packets = std::array<std::array<std::uint32_t, 8>, kBatch - 1>;

template <unsigned Fields>
void prepare(Packets& packets, const std::uint8_t* src, unsigned count) noexcept {
    static_assert(Fields == 6 || Fields == 7);
    for (unsigned i = 0; i < count; ++i) {
        auto& packet = packets[i];
        packet[0] = i + 1 == count ? detail::kEnd : detail::kContinue;
        std::memcpy(packet.data() + 1, src + i * Fields * 4, Fields * 4);
        if constexpr (Fields == 6)
            packet[7] = 0;  // host lane only, the guest retains the previous SQ value
    }
}

template <unsigned Fields>
bool emit_prepared(sh4::Ctx& c, DcMemory& dc, unsigned first, const Packets& packets,
                   unsigned count, const timing::Path& path) noexcept {
    if (!dc.try_vertex_run<Fields, false>(first, count,
                                          [&](unsigned i) { return packets[i].data(); }))
        return false;
    // The preflight ruled out interrupts, aliases, MMIO and tracing. Only
    // the final register file is observable across this uninterrupted run.
    c.r[0] = first + (count - 1) * 32;
    c.r[1] = 0;
    c.r[2] += count * Fields * 4;
    std::memcpy(c.r + 3, packets[count - 1].data(), (Fields + 1) * 4);
    c.t = 1;
    c.cycles += detail::vertex_cycles(count, path[8], path[9], path[10]);
    return true;
}

// Start and the three whole-strip routines share the same prefix. The
// segmented version returns after the header. It never reads the next draw.
template <bool Segmented>
Fallback submit(sh4::Ctx& c, Memory& m, const timing::Path& path, const DrawCalls& calls,
                DrawBindings bindings, std::uint32_t entry, Strip format) noexcept {
    if (!sdk::enabled(sdk::Module::Ninja))
        return Fallback::Disabled;
    if (path.size() != (Segmented ? 8 : 13) || calls.color.size() != 9 ||
        format > Strip::TextureHEx)
        return Fallback::Arguments;
    const bool polygon = format == Strip::Polygon;
    const bool hex = format == Strip::TextureHEx;
    const bool alpha = c.r[Segmented ? 4 : 6] != 0;
    const unsigned vertices = Segmented ? 0 : c.r[5];
    if (!Segmented && !detail::valid_strip_count(vertices))
        return Fallback::Arguments;
    auto* dc = detail::checked_memory(m);
    if (!dc)
        return Fallback::Tracing;
    const auto v = bindings.vertex;
    const auto stack_size = Segmented ? 8u : polygon ? 16u : hex ? 28u : 24u;
    const auto stack = c.r[15] - stack_size;
    if (!words(m, v.context) || !words(m, v.lists) || !words(m, v.active) ||
        !words(m, bindings.control) || !words(m, stack, stack_size))
        return Fallback::Source;
    const unsigned input = c.r[4];
    const unsigned input_stride = polygon ? 16 : hex ? 28 : 24;
    if constexpr (Segmented) {
        if (!words(m, bindings.cursor))
            return Fallback::Destination;
    } else {
        if (!words(m, input, input_stride * vertices))
            return Fallback::Source;
    }
    const auto header = m.read32(v.context);
    const auto lists = m.read32(v.lists);
    const auto offset = alpha ? 8u : 0u;
    if (!words(m, header, 28) || !words(m, lists, offset + 4))
        return Fallback::Source;
    const auto cursor = lists + offset;
    const auto queue = m.read32(cursor);
    // Reserve the *selected* path, including all calls, before the first
    // write. An immediate HEx uses the same colour mode on both list types.
    const unsigned mode = (polygon ? 2
                           : hex   ? 14
                                   : 10) |
                          (alpha || (!Segmented && hex) ? 0x02100000u : 0x00080000u);
    const auto color = detail::select_color(calls.color, m.read32(bindings.control), mode);
    const unsigned header_cost = polygon ? (alpha ? calls.solid_alpha : calls.solid)
                                         : (alpha ? calls.texture_alpha : calls.texture);
    if (!header_cost || (!Segmented && !calls.end))
        return Fallback::Arguments;
    const auto before_color = std::uint64_t{path[0]} + (alpha ? 0 : path[1]) + path[alpha ? 2 : 5];
    const auto before_header = path[alpha ? 3 : 6];
    const auto after_header = std::uint64_t{alpha ? path[4] : 0u} + path[7];
    auto cost = before_color + color.cycles + before_header + header_cost + after_header;
    if constexpr (!Segmented)
        cost += detail::vertex_cycles(vertices, path[8], path[9], path[10]) + path[11] + calls.end +
                path[12];
    if (!path.fits(c, cost))
        return Fallback::Budget;

    // The saved PR and arguments must survive until the pops. In particular
    // a valid SQ-to-RAM mapping can still overwrite the return address.
    for (auto word : {v.context, v.lists, v.active, bindings.control, cursor})
        if (overlaps_ram(stack, stack_size, word) || overlaps_ram(header, 28, word))
            return Fallback::Destination;
    if (overlaps_ram(stack, stack_size, header, 28))
        return Fallback::Destination;
    // Preflight the header and every burst before committing any guest write.
    // Only scratch storage is batched. No allocation depends on the guest count.
    bool direct = false;
#if defined(_M_X64) || defined(__x86_64__)
    pvr::HostDraw* host = nullptr;
    DcMemory::SqRun run;
    if constexpr (!Segmented) {
        host = pvr::HostDraw::current();
        if (host && dc->probe_sq_run(queue, vertices + 1, run)) {
            const auto bytes = vertices * input_stride;
            const auto size = (vertices + 1) * 32;
            // All comparisons are physical. Reject self-modifying inputs and
            // any overlap with live state, including the cursor's delay-slot store.
            direct = !overlaps_ram(input, bytes, stack, stack_size) &&
                     !overlaps_ram(input, bytes, header, 28) &&
                     !overlaps_ram(input, bytes, v.active) &&
                     !overlaps_ram(input, bytes, run.offset, size) &&
                     !overlaps_ram(run.offset, size, stack, stack_size) &&
                     !overlaps_ram(run.offset, size, header, 28);
            for (auto word : {v.context, v.lists, v.active, bindings.control, cursor})
                direct = direct && !overlaps_ram(run.offset, size, word);
        }
    }
#endif
    std::array<std::uint32_t, kBatch> offsets;
    for (unsigned base = 0; !direct && base <= vertices; base += kBatch) {
        const auto bursts = std::min(kBatch, vertices + 1 - base);
        if (!dc->sq_maps_to_ram(queue + 32 * base, bursts, offsets))
            return Fallback::Destination;
        for (unsigned i = 0; i < bursts; ++i) {
            if (overlaps_ram(offsets[i], 32, stack, stack_size) ||
                overlaps_ram(offsets[i], 32, v.lists) || overlaps_ram(offsets[i], 32, v.active))
                return Fallback::Destination;
        }
    }

    Packets packets;
    bool prepared = false;
    std::span<const std::byte> deferred;
    if constexpr (!Segmented) {
        if (auto* trace = pvr::DrawTrace::current(); !direct && trace) {
            if (trace->ninja() && !polygon && vertices < kBatch) {
                const auto bytes = vertices * input_stride;
                prepared = !overlaps_ram(input, bytes, stack, stack_size) &&
                           !overlaps_ram(input, bytes, header, 28) &&
                           !overlaps_ram(input, bytes, v.active);
                for (unsigned i = 0; prepared && i <= vertices; ++i)
                    prepared = !overlaps_ram(input, bytes, offsets[i], 32);
                if (prepared) {
                    const auto* src = dc->ram() + (input & (DcMemory::kRamSize - 1));
                    if (hex)
                        prepare<7>(packets, src, vertices);
                    else
                        prepare<6>(packets, src, vertices);
                    trace->event(pvr::DrawTrace::Destination, {queue, vertices + 1});
                    const auto snapshot = std::as_bytes(std::span{packets}.first(vertices));
                    if (trace->packs_strips())
                        deferred = snapshot;
                    else
                        trace->bytes(pvr::DrawTrace::Inputs, {queue, 32, 1}, snapshot);
                }
            }
            if (!prepared)
                detail::trace_destination(m, v.lists, offset, vertices + 1, &c, format);
        }
    }

    // Reproduce the save area as guest writes, including dead words. Every
    // path below is committed and cannot request a fallback.
    const auto sp = c.r[15];
    const auto push = [&](std::uint32_t x) { m.write32(c.r[15] -= 4, x); };
    if constexpr (!Segmented) {
        if (hex) {
            push(c.pr);
            push(c.r[10]);
        }
        if (!polygon) {
            push(c.r[9]);
            push(c.r[8]);
        }
        if (!hex)
            push(c.pr);
        push(c.r[4]);
        push(c.r[5]);
    } else {
        push(c.pr);
    }
    c.cycles += before_color;
    c.r[4] = mode;
    detail::apply_color(c, m, color, v.context, bindings.control, header);
    c.cycles += before_header;
#if defined(_M_X64) || defined(__x86_64__)
    if (direct) {
        host->observe_descriptor(v.lists);
        direct =
            submit_host(*host, c, *dc, run, queue, header, alpha, input, input_stride, vertices);
        if (direct) {
            m.write32(v.active, cursor);
            c.cycles += header_cost + after_header +
                        detail::vertex_cycles(vertices, path[8], path[9], path[10]);
        }
    }
#endif
    // A rejected handoff still executes the original preflighted SQ path.
    // The save area and colour stores above always run exactly once.
    if (!direct) {
        pvr::DrawTrace::Strip strip(dc->ram(), queue, vertices + 1, deferred);
        detail::emit_header(c, *dc, v, !polygon, alpha, header, queue, header_cost);
        c.cycles += after_header;
        if constexpr (!Segmented) {
            c.r[2] = m.read32(c.r[15] + 4);
            const auto first = queue + 32;
            const bool emitted =
                prepared && (hex ? emit_prepared<7>(c, *dc, first, packets, vertices, path)
                                 : emit_prepared<6>(c, *dc, first, packets, vertices, path));
            if (hex && !emitted)
                detail::emit_vertices<7>(c, *dc, first, vertices, path[8], path[9], path[10]);
            else if (!polygon && !emitted)
                detail::emit_vertices<6>(c, *dc, first, vertices, path[8], path[9], path[10]);
            else if (polygon)
                detail::emit_vertices<4>(c, *dc, first, vertices, path[8], path[9], path[10]);
            strip.finish();
        }
    }
    if constexpr (Segmented) {
        c.pc = entry + (alpha ? 0x10 : 0x22);
        c.r[2] = bindings.cursor;
        m.write32(bindings.cursor, c.r[0]);
    } else {
        c.r[0] += 32;
        c.r[4] = c.r[0];
        c.pc = entry + (polygon ? 0x84 : hex ? 0x7a : 0x8e);
        c.cycles += path[11];
        detail::close_list(c, m, v.active, cursor, calls.end);
        if (!polygon) {
            const auto saved = sp - (hex ? 16 : 8);
            c.r[8] = m.read32(saved);
            c.r[9] = m.read32(saved + 4);
            if (hex)
                c.r[10] = m.read32(saved + 8);
        }
        c.cycles += path[12];
    }
    c.r[15] = sp;
    return Fallback::None;
}

}  // namespace

bool start_2d(sh4::Ctx& c, Memory& m, const timing::Path& path, const DrawCalls& calls,
              DrawBindings bindings, std::uint32_t entry, Strip format, Fallback* reason) noexcept {
    detail::trace_destination(m, bindings.vertex.lists, c.r[4] ? 8u : 0u, 1, &c, format);
    return finish(reason, submit<true>(c, m, path, calls, bindings, entry, format));
}

bool end_2d(sh4::Ctx& c, Memory& m, const timing::Path& path, const DrawCalls& calls,
            DrawBindings bindings, std::uint32_t entry, Fallback* reason) noexcept {
    if (!sdk::enabled(sdk::Module::Ninja))
        return finish(reason, Fallback::Disabled);
    if (path.size() != 1 || !calls.end)
        return finish(reason, Fallback::Arguments);
    if (!path.fits(c, path.total() + calls.end))
        return finish(reason, Fallback::Budget);
    if (!detail::checked_memory(m))
        return finish(reason, Fallback::Tracing);
    const auto active = bindings.vertex.active;
    if (!words(m, active) || !words(m, bindings.cursor))
        return finish(reason, Fallback::Source);
    const auto cursor = m.read32(active);
    if (!words(m, cursor))
        return finish(reason, Fallback::Destination);
    c.r[4] = m.read32(bindings.cursor);
    c.pc = entry + 4;
    c.cycles += path[0];
    detail::close_list(c, m, active, cursor, calls.end);
    return finish(reason, Fallback::None);
}

bool draw_strip(sh4::Ctx& c, Memory& m, const timing::Path& path, const DrawCalls& calls,
                DrawBindings bindings, std::uint32_t entry, Strip format,
                Fallback* reason) noexcept {
    const auto status = submit<false>(c, m, path, calls, bindings, entry, format);
    // The AOT fallback will emit its own PREFs. It still needs a snapshot
    // of the original entry arguments, even on an insufficient cycle budget.
    if (status != Fallback::None)
        detail::trace_destination(m, bindings.vertex.lists, c.r[6] ? 8u : 0u, 1u + c.r[5], &c,
                                  format);
    return finish(reason, status);
}

}  // namespace dream::native::ninja
