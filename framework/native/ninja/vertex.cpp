#include "native/ninja/draw.h"

#if defined(_M_X64) || defined(__x86_64__)
#include "dream/runtime/pvr/host_draw.h"
#endif

#include "native/ninja/draw_internal.h"

namespace dream::native::ninja {
using detail::finish;
using detail::words;

bool start_vertex(sh4::Ctx& c, Memory& m, const timing::Path& path, VertexBindings bindings,
                  Header format, Fallback* reason) noexcept {
    if (!sdk::enabled(sdk::Module::Ninja))
        return finish(reason, Fallback::Disabled);
    if (format > Header::TextureTranslucent || path.size() != 1)
        return finish(reason, Fallback::Arguments);
    if (!path.fits(c))
        return finish(reason, Fallback::Budget);
    auto* dc = detail::checked_memory(m);
    if (!dc)
        return finish(reason, Fallback::Tracing);
    if (!words(m, bindings.context) || !words(m, bindings.lists) || !words(m, bindings.active))
        return finish(reason, Fallback::Source);
    const bool translucent =
        format == Header::SolidTranslucent || format == Header::TextureTranslucent;
    const bool textured = format == Header::Texture || format == Header::TextureTranslucent;
    const auto context = m.read32(bindings.context);
    const auto lists = m.read32(bindings.lists);
    const unsigned offset = translucent ? 8 : 0;
    if (!words(m, context, textured ? 16 : 12) || !words(m, lists, offset + 4))
        return finish(reason, Fallback::Source);
    const auto queue = m.read32(lists + offset);
    if (!dc->sq_maps_to_ram(queue, 1))
        return finish(reason, Fallback::Destination);

    detail::emit_header(c, *dc, bindings, textured, translucent, context, queue, path[0]);
    return finish(reason, Fallback::None);
}

void detail::emit_header(sh4::Ctx& c, mem::DcMemory& m, VertexBindings bindings, bool textured,
                         bool translucent, std::uint32_t context, std::uint32_t queue,
                         std::uint32_t cost) noexcept {
    const unsigned offset = translucent ? 8 : 0;
    bool submitted = false;
#if defined(_M_X64) || defined(__x86_64__)
    if (auto* host = pvr::HostDraw::current()) {
        mem::DcMemory::SqRun run;
        if (m.probe_sq_run(queue, 1, run)) {
            host->observe_descriptor(bindings.lists);
            auto sq = m.store_queues();
            auto& bank = sq[(queue >> 5) & 1];
            const std::array<std::uint32_t, 4> material{
                m.read32(context), m.read32(context + 4),
                header_shading(m.read32(context + 8), translucent),
                textured ? m.read32(context + 12) : bank[3]};
            if (host->header(run.offset, queue, material, sq)) {
                std::memcpy(bank.data(), material.data(), 16);
                m.commit_sq_run(run, sq);
                submitted = true;
            }
        }
    }
#endif
    if (!submitted) {
        if (textured)
            m.sq_write32(queue + 12, m.read32(context + 12));
        m.sq_write32(queue + 8, header_shading(m.read32(context + 8), translucent));
        m.sq_write32(queue + 4, m.read32(context + 4));
        m.sq_write32(queue, m.read32(context));
        m.sq_flush(queue);
    }

    // Re-read the list pointer after PREF. The flush can replace that word
    // through a RAM mirror, so publishing the cached pointer would be wrong.
    const auto active = m.read32(bindings.lists) + offset;
    m.write32(bindings.active, active);
    c.r[0] = c.r[4] = queue + 32;
    c.r[5] = bindings.context;
    c.r[6] = bindings.lists;
    if (translucent) {
        c.r[2] = bindings.active;
        c.r[3] = active;
    } else {
        c.r[1] = active;
        c.r[2] = kOpaqueMask;
        c.r[3] = kOpaqueBits;
    }
    c.cycles += cost;
}

bool end_vertex(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t active,
                Fallback* reason) noexcept {
    if (!sdk::enabled(sdk::Module::Ninja))
        return finish(reason, Fallback::Disabled);
    if (path.size() != 1)
        return finish(reason, Fallback::Arguments);
    if (!path.fits(c))
        return finish(reason, Fallback::Budget);
    if (!detail::checked_memory(m))
        return finish(reason, Fallback::Tracing);
    if (!words(m, active))
        return finish(reason, Fallback::Source);
    const auto cursor = m.read32(active);
    if (!words(m, cursor))
        return finish(reason, Fallback::Destination);
    detail::close_list(c, m, active, cursor, path[0]);
    return finish(reason, Fallback::None);
}

void detail::close_list(sh4::Ctx& c, Memory& m, std::uint32_t active, std::uint32_t cursor,
                        std::uint32_t cost) noexcept {
    c.r[2] = active;
    c.r[3] = cursor;
    c.cycles += cost;
    m.write32(cursor, c.r[4]);  // RTS delay slot
}

}  // namespace dream::native::ninja
