#include "native/ninja/context.h"

#include "native/ninja/context_detail.h"

namespace dream::native::ninja {

bool set_current_context(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t table,
                         std::uint32_t current) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    if (path.size() != 1 || !path.fits(c) || !detail::ready(m) || !detail::words(m, current))
        return false;
    const auto index = c.r[4];
    c.t = index >> 31;
    c.r[2] = table;
    c.r[3] = current;
    c.r[4] = table + index * 48u;
    c.cycles += path[0];
    m.write32(current, c.r[4]);
    return attempt.finish(true);
}

bool init_context(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    const auto ctx = c.r[4];
    if (path.size() != 1 || !path.fits(c) || !detail::ready(m) || !detail::words(m, ctx, 44))
        return false;

    // Defaults of the verified 11-word initializer. Keep the texture list
    // clear in the return delay slot and preserve the unused word at +44.
    constexpr std::uint32_t isp = 0xc8000000u;
    constexpr std::uint32_t tsp = 0x949004c0u;
    c.r[2] = 0x00080012u;
    c.r[3] = isp << 2;
    c.r[5] = 0;
    c.r[6] = ~0u;
    m.write32(ctx, 0x808c0000u);
    m.write32(ctx + 4, isp);
    m.write32(ctx + 8, tsp);
    m.write32(ctx + 12, 0);
    m.write32(ctx + 16, tsp);
    m.write32(ctx + 20, 0);
    m.write32(ctx + 24, c.r[2]);
    m.write32(ctx + 28, ~0u);
    m.write32(ctx + 32, ~0u);
    m.write32(ctx + 36, c.r[3]);
    c.cycles += path[0];
    m.write32(ctx + 40, 0);
    return attempt.finish(true);
}

bool set_context_field(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t current,
                       ContextField field) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    if (path.size() != 1 || !path.fits(c) || !detail::ready(m) || !detail::words(m, current))
        return false;
    const auto ctx = m.read32(current);
    if (!detail::words(m, ctx, 12))
        return false;

    c.r[5] = current;
    c.r[1] = static_cast<std::uint32_t>(field);
    c.r[3] = c.r[2] = ctx;
    c.r[0] = (m.read32(ctx + 8) & c.r[1]) | c.r[4];
    c.cycles += path[0];
    m.write32(ctx + 8, c.r[0]);
    return attempt.finish(true);
}

}  // namespace dream::native::ninja
