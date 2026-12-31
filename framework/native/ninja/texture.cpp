#include "native/ninja/texture.h"

#include "native/ninja/context_detail.h"

namespace dream::native::ninja {
namespace {

// All three prefixes save registers to the guest stack before reading the
// descriptor. Only preview reads if the two ranges cannot alias via RAM mirrors.
bool descriptor(const sh4::Ctx& c, const Memory& m, unsigned stack_bytes) noexcept {
    const auto desc = c.r[4];
    const auto stack = c.r[15] - stack_bytes;
    constexpr auto mask = mem::DcMemory::kRamSize - 1u;
    return detail::ready(m) && detail::words(m, desc, 32) && detail::words(m, stack, stack_bytes) &&
           ((desc & mask) + 32 <= (stack & mask) || (stack & mask) + stack_bytes <= (desc & mask));
}

void save(sh4::Ctx& c, Memory& m, std::uint32_t value) noexcept {
    c.r[15] -= 4;
    m.write32(c.r[15], value);
}

}  // namespace

bool find_texture(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t table,
                  std::uint32_t length) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    if (path.size() != 10 || !detail::ready(m) || !detail::words(m, table) ||
        !detail::words(m, length))
        return false;
    const auto size = m.read32(length);
    const auto base = m.read32(table);
    if (size > mem::DcMemory::kRamSize / 24 || (size && !detail::words(m, base, size * 24)))
        return false;

    // Finish the read-only scan before updating any registers. A poll that
    // falls inside the loop must see the original label and loop counters.
    std::uint64_t cycles = path[0] + path[7];
    std::uint32_t handle = c.r[3], entry = c.r[6], i = 0;
    for (; i < size; ++i) {
        cycles += path[8] + path[1];
        if (!path.fits(c, cycles))
            return false;
        entry = base + 24 * i;
        handle = m.read32(entry + 12);
        if (!handle) {
            cycles += path[2];
        } else {
            if (!detail::words(m, handle))
                return false;
            cycles += path[3];
            if (m.read32(handle) == c.r[4])
                break;
            cycles += path[4];
        }
        cycles += path[6] + path[7];
    }
    const bool found = i != size;
    cycles += path[found ? 5 : 9];
    if (!path.fits(c, cycles))
        return false;
    c.r[7] = length;
    c.r[6] = entry;
    c.r[5] = i;
    c.r[3] = handle;
    c.r[2] = found ? c.r[4] : size;
    c.r[0] = found ? i : ~0u;
    c.t = true;
    c.cycles += cycles;
    return attempt.finish(true);
}

bool release_texture(sh4::Ctx& c, Memory& m, const timing::Path& path,
                     std::uint32_t count) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    const auto tex = c.r[4];
    if (path.size() != 7 || !path.fits(c) || !detail::ready(m) || !detail::words(m, tex, 24) ||
        !detail::words(m, count))
        return false;
    const auto handle = m.read32(tex + 12);
    if (!detail::words(m, handle, 40))
        return false;

    auto cycles = path[0] + path[3] + path[6];
    c.r[6] = handle;
    c.r[7] = ~0u;
    c.r[5] = 0;
    c.r[3] = m.read32(handle + 36);
    if (static_cast<std::int32_t>(c.r[3]) > 0) {
        cycles += path[1];
    } else {
        m.write32(handle, ~0u);
        for (unsigned offset = 4; offset <= 32; offset += 4) m.write32(handle + offset, 0);
        c.r[6] = count;
        c.r[3] = m.read32(count) - 1;
        m.write32(count, c.r[3]);
        cycles += path[2];
    }
    c.r[2] = m.read32(tex + 16);
    c.t = static_cast<std::int32_t>(c.r[2]) > 0;
    if (!c.t) {
        m.write32(tex + 8, ~0u);
        m.write32(tex, 0);
        m.write32(tex + 4, 0);
        m.write32(tex + 12, 0);
        m.write32(tex + 20, 0);
    }
    c.cycles += cycles + path[c.t ? 4 : 5];
    return attempt.finish(true);
}

bool prepare_texture_upload(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    const auto requested = c.r[7] & ~3u;
    const auto offset = c.r[6] & ~3u;
    if (path.size() != 16 || !requested || !descriptor(c, m, 28))
        return false;
    const auto format = m.read32(c.r[4]);
    const auto kind = (format >> 16) & 0xff00u;
    const auto start = offset + (kind == 512 ? 4 : 0);
    const auto length = m.read32(c.r[4] + 20);
    if ((format & 0xffffu) == 3 || start < offset || start >= length)
        return false;
    const auto remaining = length - start;
    const auto cost = path[0] + path[1] + path[2] + path[5] +
                      (kind == 512 ? path[7] : path[6] + path[8]) + path[9] + path[10] + path[12] +
                      path[remaining > requested ? 14 : 13];
    if (!path.fits(c, cost + path[15]))
        return false;

    save(c, m, c.r[14]);
    save(c, m, c.r[13]);
    save(c, m, c.r[12]);
    save(c, m, c.pr);
    c.r[15] -= 12;
    m.write32(c.r[15] + 4, offset);
    m.write32(c.r[15], format);
    m.write32(c.r[15] + 8, kind);
    c.r[13] = requested;
    c.r[1] = 0xff00;
    c.r[2] = kind;
    c.r[0] = format & 0xffffu;
    c.r[14] = start;
    c.r[6] = length;
    c.t = remaining > requested;
    c.r[12] = c.t ? requested : remaining;
    c.r[3] = m.read32(c.r[4] + 28);
    c.cycles += cost;
    return attempt.finish(true);
}

bool size_vq(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    if (path.size() != 8 || !descriptor(c, m, 12))
        return false;
    const auto flags = m.read32(c.r[4] + 24);
    if (flags & 0x80000000u)
        return false;
    const auto width = m.read32(c.r[4] + 12);
    const auto height = m.read32(c.r[4] + 16);
    const bool tiny = width == 8 && height == 8;
    const auto cost =
        path[0] + path[1] + path[4] + (width == 8 ? path[5] : 0) + (tiny ? path[6] : 0);
    if (!path.fits(c, cost + path[7]))
        return false;
    save(c, m, c.r[14]);
    save(c, m, c.r[13]);
    save(c, m, c.pr);
    c.r[3] = 0x80000000u;
    c.r[2] = flags;
    c.r[13] = width;
    c.r[14] = height;
    c.macl = width * height;
    c.r[0] = width == 8 ? height : width;
    c.r[5] = (c.macl >> 2) + (tiny ? 16 : 0);
    c.t = tiny;
    c.cycles += cost;
    return attempt.finish(true);
}

bool size_palettized(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    if (path.size() != 11 || !descriptor(c, m, 8) || (m.read32(c.r[4] + 24) & 0x80000000u))
        return false;
    const auto format = m.read32(c.r[4] + 8);
    constexpr std::uint32_t pal4 = 0x28000000u;
    const auto cost = path[0] + path[1] + path[7] + path[8] + (format == pal4 ? path[9] : 0);
    if (!path.fits(c, cost + path[10]))
        return false;

    save(c, m, c.r[14]);
    save(c, m, c.pr);
    c.r[14] = c.r[4];
    c.r[4] = m.read32(c.r[14] + 12);
    c.r[5] = m.read32(c.r[14] + 16);
    c.macl = c.r[4] * c.r[5];
    c.r[2] = pal4;
    c.r[3] = format;
    c.r[6] = format == pal4 ? c.macl >> 1 : c.macl;
    c.t = format == pal4 && (c.macl & 1);
    c.cycles += cost;
    return attempt.finish(true);
}

}  // namespace dream::native::ninja
