#include "native/ninja/palette.h"

#include "native/ninja/context_detail.h"

namespace dream::native::ninja {
namespace {
constexpr std::uint32_t bank_clear = 0xf81fffffu;
constexpr std::uint32_t uncached = 0xa0000000u;
constexpr std::uint32_t palette = 0x005f9000u;
constexpr std::uint32_t slots = 1024;
}  // namespace

bool set_palette_bank(sh4::Ctx& c, Memory& m, const timing::Path& path,
                      std::uint32_t current) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    if (path.size() != 1 || !path.fits(c) || !detail::ready(m) || !detail::words(m, current))
        return false;
    const auto ctx = m.read32(current);
    if (!detail::words(m, ctx, 16))
        return false;
    c.r[6] = current;
    c.r[2] = 63;
    c.r[1] = 21;
    c.r[4] = (c.r[4] & 63) << 21;
    c.r[3] = ctx;
    c.r[5] = (m.read32(ctx + 12) & bank_clear) | c.r[4];
    c.cycles += path[0];
    m.write32(ctx + 12, c.r[5]);
    return attempt.finish(true);
}

bool set_palette_bank_ln(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    const auto tex = c.r[4];
    if (path.size() != 12 || !detail::ready(m) || !detail::words(m, tex, 16))
        return false;
    const auto desc = m.read32(tex + 12);
    if (!detail::words(m, desc, 8))
        return false;
    const auto kind = m.read32(desc + 4) >> 24;
    if (kind < 5 || kind > 8)
        return false;
    // Texture types 5/6 select a 16-entry bank. Types 7/8 select a
    // 256-entry bank, so the low four bits of the selector are ignored.
    const bool small = kind < 7;
    auto cycles = path[0] + path[2 * (kind - 5) + 1] + path[small ? 9 : 10] + path[11];
    for (unsigned n = 5; n < kind; ++n) cycles += path[2 * (n - 4)];
    if (!path.fits(c, cycles))
        return false;
    c.r[0] = kind << 8;
    c.t = true;
    c.r[3] = bank_clear;
    c.r[6] = (c.r[5] & (small ? 63u : 48u)) << 21;
    c.r[2] = 21;
    m.write32(tex + 4, m.read32(tex + 4) & bank_clear);
    c.r[1] = m.read32(tex + 4) | c.r[6];
    m.write32(tex + 4, c.r[1]);
    m.write32(tex + 8, c.r[5]);
    c.cycles += cycles;
    return attempt.finish(true);
}

bool palette_bank_num(sh4::Ctx& c, Memory& m, const timing::Path& path,
                      std::uint32_t current) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    const auto index = c.r[4];
    if (path.size() != 1 || !path.fits(c) || !detail::ready(m) || !detail::words(m, current) ||
        !detail::words(m, c.r[15] - 4) || index >= mem::DcMemory::kRamSize / 12)
        return false;
    const auto ctx = m.read32(current);
    if (!detail::words(m, ctx, 44))
        return false;
    const auto list = m.read32(ctx + 40);
    if (!detail::words(m, list))
        return false;
    const auto base = m.read32(list);
    if (!detail::words(m, base, (index + 1) * 12))
        return false;
    c.r[2] = current;
    c.r[1] = base;
    c.t = index >> 31;
    c.r[3] = c.r[4] = m.read32(base + index * 12 + 8);
    c.r[15] -= 4;
    m.write32(c.r[15], c.r[3]);
    // The tail already includes the cycles for this straight-line prefix.
    return attempt.finish(true);
}

bool prepare_palette_mode(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t mode,
                          std::uint32_t bits) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    if (path.size() != 15 || !detail::ready(m) || !detail::words(m, mode) ||
        !detail::words(m, bits))
        return false;
    const auto value = c.r[4];
    auto cost = path[0];
    if (value != 0)
        cost += path[1];
    if (value > 1)
        cost += path[3];
    if (value > 2)
        cost += path[5];
    switch (value) {
        case 0:
            cost += path[8];
            break;
        case 1:
            cost += path[2] + path[9];
            break;
        case 2:
            cost += path[4] + path[10];
            break;
        case 6:
            cost += path[6] + path[11];
            break;
        default:
            cost += path[7] + path[12];
            break;
    }
    if (value != 6)
        cost += path[13];
    if (!path.fits(c, cost + path[14]))
        return false;
    c.r[0] = value;
    c.r[3] = mode;
    c.r[6] = bits;
    c.r[5] = 0;
    c.t = value <= 2 || value == 6;
    m.write32(mode, value);
    if (value == 6) {
        c.r[1] = 32;
        c.r[4] = 3;
        m.write32(bits, 32);
    } else {
        c.r[3] = 16;
        c.r[4] = value <= 2 ? value : 0;
        m.write32(bits, 16);
    }
    c.cycles += cost;
    return attempt.finish(true);
}

bool upload_palette16(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    const auto n = c.r[6] - c.r[4];
    if (path.size() != 2 || c.r[14] != uncached || c.r[4] >= c.r[6] || c.r[6] > slots ||
        c.r[5] != palette + 4 * c.r[4] || (c.r[7] & 1u) ||
        !path.fits(c, std::uint64_t{n} * path[0] + path[1]) || !detail::ready(m) ||
        !m.stable_poll_address(c.r[7], 2 * n))
        return false;

    // Keep the individual PVR writes and their timing. In particular these are
    // 32-bit register accesses even when the source is 16-bit.
    do {
        c.r[2] = m.read16(c.r[7]);
        c.r[7] += 2;
        c.r[3] = c.r[5] | uncached;
        c.t = ++c.r[4] >= c.r[6];
        m.write32(c.r[3], c.r[2]);
        c.cycles += path[0];
        c.r[5] += 4;
    } while (!c.t);
    return attempt.finish(true);
}

bool upload_palette32(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    const auto n = c.r[6];
    const auto offset = c.r[4] - (uncached | palette);
    if (path.size() != 2 || !n || n > slots || (offset & 3u) || offset > (slots - n) * 4 ||
        !path.fits(c, std::uint64_t{n} * path[0] + path[1]) || !detail::ready(m) ||
        !detail::words(m, c.r[5], 4 * n))
        return false;

    do {
        c.r[0] = m.read32(c.r[5]);
        c.r[5] += 4;
        c.t = --c.r[6] == 0;
        m.write32(c.r[4], c.r[0]);
        c.cycles += path[0];
        c.r[4] += 4;
    } while (!c.t);
    c.cycles += path[1];
    return attempt.finish(true);
}

}  // namespace dream::native::ninja
