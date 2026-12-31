#include "native/ninja/matrix.h"

#include "dream/runtime/sh4/ops.h"

#include "native/ninja/context_detail.h"

namespace dream::native::ninja {
namespace {

bool single(const sh4::Ctx& c, const Memory& m) noexcept {
    return !(c.fpscr & (sh4::FPSCR_PR | sh4::FPSCR_SZ)) && detail::ready(m);
}

void load_xf(sh4::Ctx& c, Memory& m, std::uint32_t source) noexcept {
    for (unsigned i = 0; i < 16; i += 2)
        sh4::fmov_pair_load(c, i + 1, sh4::read_pair(m, source + 4 * i));
}

bool stack(sh4::Ctx& c, Memory& m, const timing::Path& path, bool push) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    if (path.size() != 6 || !single(c, m) || !detail::words(m, c.gbr, 396))
        return false;
    const auto limit = m.read32(c.gbr + (push ? 392 : 384));
    const auto top = m.read32(c.gbr + 388);
    const bool blocked = top == limit;
    const auto data = push ? top + 64 : top;
    // POP prefetches even on the empty branch. Do not swallow an SQ flush.
    if ((!push && (top & 0xfc000000u) == 0xe0000000u) || (!blocked && !detail::words(m, data, 64)))
        return false;
    const auto cost = path[0] + (blocked ? path[2] : path[1] + path[3] + path[4] + path[5]);
    if (!path.fits(c, cost))
        return false;

    c.r[1] = limit;
    c.t = blocked;
    if (!blocked) {
        if (push) {
            m.write32(c.gbr + 388, data);
            // Both MOVCA.L stores precede the descending doubleword copies.
            m.write32(data, data);
            m.write32(data + 32, data + 32);
            for (unsigned i = 16; i != 0; i -= 2)
                sh4::write_pair(m, data + 4 * (i - 2), sh4::fmov_pair_store(c, i - 1));
        } else {
            load_xf(c, m, data);
            m.write32(c.gbr + 388, top - 64);
        }
    }
    c.r[0] = !blocked;
    c.cycles += cost;
    return attempt.finish(true);
}

}  // namespace

bool push_matrix_ex(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept {
    return stack(c, m, path, true);
}

bool pop_matrix_ex(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept {
    return stack(c, m, path, false);
}

bool unit_matrix(sh4::Ctx& c, Memory& m, const timing::Path& path,
                 std::uint32_t identity) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    const auto dst = c.r[4];
    if (path.size() != 5 || !single(c, m) || !detail::words(m, identity, 64) ||
        (dst && !detail::words(m, dst, 64)))
        return false;
    const auto cost = path[0] + (dst ? path[1] + path[4] : path[2] + path[3]);
    if (!path.fits(c, cost))
        return false;

    c.t = !dst;
    if (!dst) {
        load_xf(c, m, identity);
    } else {
        // Preserve the two groups of eight loads followed by reverse stores.
        // The destination may alias the second half of the source through a mirror.
        for (unsigned offset : {0u, 32u}) {
            for (unsigned i = 0; i < 8; ++i)
                c.fr[i] = sh4::u2f(m.read32(identity + offset + 4 * i));
            for (unsigned i = 8; i > 0; --i)
                m.write32(dst + offset + 4 * (i - 1), sh4::f2u(c.fr[i - 1]));
        }
        c.r[4] += 32;
    }
    c.r[5] = identity + 64;
    c.cycles += cost;
    return attempt.finish(true);
}

bool calc_point(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept {
    const sdk::Attempt attempt(sdk::Module::Ninja);
    const auto matrix = c.r[4];
    const auto dst = c.r[6];
    if (path.size() != 3 || !single(c, m) || !detail::words(m, c.r[5], 12) ||
        !detail::words(m, dst, 12) || (matrix && !detail::words(m, matrix, 64)))
        return false;
    const auto cost = path[0] + path[matrix ? 2 : 1];
    if (!path.fits(c, cost))
        return false;
    c.t = !matrix;
    for (unsigned i = 0; i < 3; ++i) c.fr[i] = sh4::u2f(m.read32(c.r[5] + 4 * i));
    c.r[5] += 12;
    c.fr[3] = 1.0f;
    if (!matrix) {
        sh4::ftrv(c, 0);
        for (unsigned i = 3; i > 0; --i) m.write32(dst + 4 * (i - 1), sh4::f2u(c.fr[i - 1]));
    } else {
        // The SDK loads row n+1 before storing result n. This order also
        // reproduces the guest's remaining FP registers and in-place writes.
        const auto row = [&](unsigned index, unsigned base) {
            for (unsigned i = 0; i < 4; ++i)
                c.fr[base + i] = sh4::u2f(m.read32(matrix + index * 4 + i * 16));
        };
        row(0, 4);
        sh4::fipr(c, 0, 4);
        row(1, 8);
        m.write32(dst, sh4::f2u(c.fr[7]));
        sh4::fipr(c, 0, 8);
        row(2, 4);
        m.write32(dst + 4, sh4::f2u(c.fr[11]));
        sh4::fipr(c, 0, 4);
        m.write32(dst + 8, sh4::f2u(c.fr[7]));
        c.r[0] = 56;
        c.r[6] += 8;
    }
    c.cycles += cost;
    return attempt.finish(true);
}

}  // namespace dream::native::ninja
