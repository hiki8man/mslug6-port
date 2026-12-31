#include "native/ninja/draw.h"
#include "native/ninja/draw_internal.h"

namespace dream::native::ninja {

bool set_color_mode(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t context,
                    std::uint32_t control, Fallback* reason) noexcept {
    using detail::finish;
    using detail::same_word;
    using detail::words;
    if (!sdk::enabled(sdk::Module::Ninja))
        return finish(reason, Fallback::Disabled);
    // Three conditional blocks with a taken cost each, set, clear, and a common exit.
    if (path.size() != 9)
        return finish(reason, Fallback::Arguments);
    if (!detail::checked_memory(m))
        return finish(reason, Fallback::Tracing);
    const auto saved = c.r[15] - 4;
    if (!words(m, saved) || !words(m, context) || !words(m, control))
        return finish(reason, Fallback::Source);
    const auto header = m.read32(context);
    // The first stack store must not change the pointer or preflighted flags.
    // The two context stores must leave the guest's pointer cell intact.
    if (!words(m, header, 28) || same_word(saved, context) || same_word(saved, control) ||
        same_word(header, context) || same_word(header + 8, context))
        return finish(reason, Fallback::Destination);

    const auto color = detail::select_color(path, m.read32(control), c.r[4]);
    if (!path.fits(c, color.cycles))
        return finish(reason, Fallback::Budget);
    detail::apply_color(c, m, color, context, control, header);
    return finish(reason, Fallback::None);
}

detail::Color detail::select_color(const timing::Path& path, std::uint32_t flags,
                                   std::uint32_t mode) noexcept {
    const bool forced = (flags & 0x400) != 0;
    const bool conditional = (flags & 0x1000) != 0;
    const bool suppress = (mode & 0x02100000) != 0;
    const bool set = forced || (conditional && !suppress);
    std::uint64_t cycles = path[0];
    if (forced) {
        cycles += path[1];
    } else {
        cycles += path[2];
        if (!conditional) {
            cycles += path[3];
        } else {
            cycles += path[4];
            if (suppress)
                cycles += path[5];
        }
    }
    cycles += path[set ? 6 : 7];
    cycles += path[8];
    return {cycles, forced, conditional, suppress, set};
}

void detail::apply_color(sh4::Ctx& c, Memory& m, const Color& color, std::uint32_t context,
                         std::uint32_t control, std::uint32_t header) noexcept {
    const auto [cycles, forced, conditional, suppress, set] = color;
    const auto saved = c.r[15] - 4;
    const auto mode = c.r[4];
    m.write32(saved, c.r[14]);
    constexpr unsigned pcw_fields = 0x020000ff;
    constexpr unsigned tsp_fields = 0x00100000;
    auto pcw = (m.read32(header) & ~pcw_fields) | (mode & pcw_fields);
    const auto tsp = (m.read32(header + 8) & ~tsp_fields) | (mode & tsp_fields);
    pcw = (pcw & ~0x80u) | (set ? 0x80u : 0u);
    m.write32(header, pcw);
    m.write32(header + 8, tsp);
    m.write32(header + 24, mode);

    // Each exit retains the last TST result, even if two paths produce the same PCW.
    if (!forced)
        c.r[0] = 0x1000;
    c.t = !forced && (!conditional || !suppress);
    c.r[1] = set ? 0x80u : control;
    c.r[2] = c.r[3] = header;
    c.r[5] = pcw;
    c.r[6] = tsp;
    c.r[7] = context;
    c.cycles += cycles;
    c.r[14] = m.read32(saved);  // delay slot, possibly aliased by a context store
}

}  // namespace dream::native::ninja
