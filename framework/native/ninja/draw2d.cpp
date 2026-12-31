#include <cstring>

#if defined(_M_X64) || defined(__x86_64__)
#include "dream/runtime/pvr/host_draw.h"
#endif

#include "native/ninja/draw.h"
#include "native/ninja/draw_internal.h"

namespace dream::native::ninja {
namespace {

#if defined(_M_X64) || defined(__x86_64__)
// StartVertex has already flushed a real header. Only claim SetData if the
// consumer still owns that header and the entire strip fits before the next
// poll. A miss must leave even the FR8 save slot untouched for the normal path.
bool submit_data(pvr::HostDraw& host, sh4::Ctx& c, mem::DcMemory& dc, unsigned parameters,
                 unsigned cursor, unsigned queue, unsigned stride, std::uint64_t cycles,
                 unsigned final_cost) noexcept {
    using detail::overlaps_ram;
    const auto count = c.r[5], input = c.r[4];
    mem::DcMemory::SqRun run;
    if (count < 3 || !dc.probe_sq_run(queue, count, run) || run.offset < 32 ||
        dc.read32(parameters) != detail::kContinue || dc.read32(parameters + 4) != detail::kEnd)
        return false;

    const auto begin = run.offset - 32, bytes = (count + 1) * 32;
    const bool textured = stride != 16;
    const auto saved = c.r[15] - 4;
    if (overlaps_ram(begin, bytes, input, count * stride) ||
        overlaps_ram(begin, bytes, parameters, 12) || overlaps_ram(begin, bytes, cursor) ||
        (textured &&
         (overlaps_ram(begin, bytes, saved) || overlaps_ram(input, count * stride, saved) ||
          overlaps_ram(parameters, 12, saved))))
        return false;

    // SetData uses paired stores. Polygon writes FR5 (the end marker) to
    // word 7, TextureEx writes the incoming FR7, and HEx supplies it in RAM.
    std::uint32_t last_word = detail::kEnd;
    if (stride == 24)
        std::memcpy(&last_word, c.fr + 7, 4);
    auto sq = dc.store_queues();
    const auto* src = dc.ram() + (input & (mem::DcMemory::kRamSize - 1));
    const detail::VertexTail tail(src, stride, count);
    if (!host.submit_vertices(dc, run.offset, queue, sq, src, stride, count, last_word))
        return false;

    // The saved word cannot alias the cursor, source or any deferred output.
    // Its reload leaves FR8 unchanged. Each pair of SZ toggles cancels.
    if (textured) {
        std::uint32_t fr8;
        std::memcpy(&fr8, c.fr + 8, 4);
        dc.write32(saved, fr8);
    }
    if (stride != 28)
        sq[0][7] = sq[1][7] = last_word;
    tail.commit(dc, run, sq, queue, stride, count);
    c.r[0] = cursor;
    c.r[1] = queue + 32 * count;
    c.r[4] += count * stride;
    c.r[5] = 0;
    c.t = 1;
    std::memcpy(c.fr, &detail::kEnd, 4);
    std::memcpy(c.fr + 1, tail.data + stride, stride);
    if (!textured)
        std::memcpy(c.fr + 5, &detail::kEnd, 4);
    // Textured paths advance the cursor before the final charge. For
    // Polygon the same write is in the RTS delay slot.
    c.cycles += cycles - (textured ? final_cost : 0u);
    dc.write32(cursor, c.r[1]);
    if (textured)
        c.cycles += final_cost;
    return true;
}
#endif

// SetData reads a whole vertex before PREF, but a flushed queue can change the
// next vertex through a RAM mirror. Never prefetch the whole strip here.
template <unsigned DataWords>
void emit_strip(sh4::Ctx& c, mem::DcMemory& m, const timing::Path& path, std::uint32_t parameters,
                std::uint32_t cursor, std::uint32_t queue) noexcept {
    constexpr bool textured = DataWords != 4;
    constexpr unsigned stride = DataWords * 4;
    const unsigned count = c.r[5];
    const auto* source = m.ram() + (c.r[4] & (mem::DcMemory::kRamSize - 1));
    // Each pair is written in register order, using the original bit patterns.
    // Polygon writes word 7 from FR5 and skips words 4 and 5. Ex writes word 7
    // from the incoming FR7. HEx consumes all seven source words.
    std::uint32_t vertex[8];
    if constexpr (textured) {
        c.r[15] -= 4;
        std::uint32_t saved;
        std::memcpy(&saved, &c.fr[8], 4);
        m.write32(c.r[15], saved);
    }
    const auto first = m.read32(parameters);
    const auto last = m.read32(parameters + 4);
    if constexpr (DataWords == 4)
        vertex[7] = last;
    if constexpr (DataWords == 6)
        std::memcpy(&vertex[7], &c.fr[7], 4);
    c.r[0] = cursor;
    --c.r[5];
    c.cycles += path[0];
    pvr::DrawTrace::Strip strip(m.ram(), queue, count);
    const auto prepare = [&](unsigned i) {
        const bool final = i + 1 == count;
        vertex[0] = final ? last : first;
        std::memcpy(vertex + 1, source + i * stride, stride);
        c.r[4] += stride;
        c.cycles += path[final ? 5 : 1];
        c.fpscr ^= sh4::FPSCR_SZ;
        c.r[1] = queue;
        if (!final)
            c.t = --c.r[5] == 0;
    };
    const auto advance = [&](unsigned i) {
        const bool final = i + 1 == count;
        c.cycles += path[final ? 6 : 2];
        c.fpscr ^= sh4::FPSCR_SZ;
        if (!final) {
            c.cycles += path[3];
            if (!c.t)
                c.cycles += path[4];
        }
        queue += 32;
    };
    if (!m.try_vertex_run<DataWords, true>(queue, count, [&](unsigned i) {
            prepare(i);
            advance(i);
            return vertex;
        })) {
        for (unsigned i = 0; i < count; ++i) {
            prepare(i);
            m.sq_write32(queue + 24, vertex[textured ? 6 : 4]);
            m.sq_write32(queue + 28, vertex[7]);
            if constexpr (textured) {
                m.sq_write32(queue + 16, vertex[4]);
                m.sq_write32(queue + 20, vertex[5]);
            }
            for (unsigned j : {2u, 3u, 0u, 1u}) m.sq_write32(queue + j * 4, vertex[j]);
            m.sq_flush(queue);
            advance(i);
        }
    }
    strip.finish();  // The cursor write below may alias the strip.
    std::memcpy(c.fr, vertex, (DataWords + 1) * 4);
    c.r[1] = queue;
    if constexpr (textured) {
        m.write32(cursor, queue);
        c.cycles += path[7];
        const auto saved = m.read32(c.r[15]);
        std::memcpy(&c.fr[8], &saved, 4);
        c.r[15] += 4;
    } else {
        std::memcpy(&c.fr[5], &last, 4);
        c.cycles += path[7];
        m.write32(cursor, queue);
    }
}

}  // namespace

bool set_data_2d(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t parameters,
                 Strip format, Fallback* reason) noexcept {
    detail::trace_destination(m, parameters + 8, 0, c.r[5], &c, format, false);
    using detail::finish;
    using detail::words;
    if (!sdk::enabled(sdk::Module::Ninja))
        return finish(reason, Fallback::Disabled);
    const auto count = c.r[5];
    if (format > Strip::TextureHEx || (c.fpscr & (sh4::FPSCR_PR | sh4::FPSCR_SZ)) ||
        path.size() != 8 || count < 2 || count > mem::DcMemory::kRamSize / 32)
        return finish(reason, Fallback::Arguments);
    // The branch after each non-final vertex is taken count - 2 times.
    const std::uint64_t loop = std::uint64_t{path[1]} + path[2] + path[3];
    const auto cycles = path[0] + loop * (count - 1) + std::uint64_t{path[4]} * (count - 2) +
                        path[5] + path[6] + path[7];
    if (!path.fits(c, cycles))
        return finish(reason, Fallback::Budget);
    auto* dc = detail::checked_memory(m);
    if (!dc)
        return finish(reason, Fallback::Tracing);
    const unsigned stride = format == Strip::Polygon ? 16 : format == Strip::TextureEx ? 24 : 28;
    if (!words(m, parameters, 12) || !words(m, c.r[4], count * stride))
        return finish(reason, Fallback::Source);
    const auto cursor = m.read32(parameters + 8);
    if (!words(m, cursor))
        return finish(reason, Fallback::Destination);
    if (format != Strip::Polygon) {
        const auto saved = c.r[15] - 4;
        if (!words(m, saved) || detail::same_word(saved, parameters + 8) ||
            detail::same_word(saved, cursor))
            return finish(reason, Fallback::Destination);
    }
    const auto queue = m.read32(cursor);
#if defined(_M_X64) || defined(__x86_64__)
    if (auto* host = pvr::HostDraw::current();
        host && submit_data(*host, c, *dc, parameters, cursor, queue, stride, cycles, path[7]))
        return finish(reason, Fallback::None);
#endif
    if (!dc->sq_maps_to_ram(queue, count))
        return finish(reason, Fallback::Destination);
    switch (format) {
        case Strip::Polygon:
            emit_strip<4>(c, *dc, path, parameters, cursor, queue);
            break;
        case Strip::TextureEx:
            emit_strip<6>(c, *dc, path, parameters, cursor, queue);
            break;
        case Strip::TextureHEx:
            emit_strip<7>(c, *dc, path, parameters, cursor, queue);
            break;
    }
    return finish(reason, Fallback::None);
}

}  // namespace dream::native::ninja
