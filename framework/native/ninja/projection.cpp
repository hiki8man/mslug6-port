#include "native/ninja/projection.h"

#include <cstring>

#include "dream/runtime/sh4/ops.h"

#include "native/ninja/draw_internal.h"

namespace dream::native::ninja::detail {
namespace {

using sh4::f2u;
using sh4::u2f;
namespace fp = sh4::fp;

// Paths include the far/near branch charges and the early return. The
// ordinary strip takes neither the far exit nor the near-clip assignment.
// Only Ex and Polygon have the extra pair of FSCHG boundaries.
std::uint64_t ordinary_cost(const timing::Path& path, bool hex, unsigned count) noexcept {
    const unsigned dt = hex ? 5 : 7;
    std::uint64_t body = std::uint64_t{path[1]} + path[3] + path[dt];
    if (!hex)
        body += std::uint64_t{path[4]} + path[5];
    return path[0] + body * count + std::uint64_t{path[dt + 1]} * (count - 1) + path[dt + 2];
}

// Validated ranges cannot straddle RAM mirrors. Reject aliases that could
// change the guest's subsequent source reads or the FP register restores.
bool overlaps(unsigned a, unsigned size, unsigned b, unsigned width) noexcept {
    a &= mem::DcMemory::kRamSize - 1;
    b &= mem::DcMemory::kRamSize - 1;
    return a < b + width && b < a + size;
}

}  // namespace

Fallback prepare_projection(Projection& out, const sh4::Ctx& c, Memory& m, const timing::Path& path,
                            Strip format, std::uint32_t screen, std::uint32_t scratch,
                            std::uint32_t sp) noexcept {
    const auto source = c.r[4];
    const auto count = c.r[5];
    const bool polygon = format == Strip::Polygon;
    const bool hex = format == Strip::TextureHEx;
    if (format > Strip::TextureHEx || count < 3 || count > Projection::capacity ||
        path.size() != (hex ? 9u : 11u) || (c.fpscr & (sh4::FPSCR_PR | sh4::FPSCR_SZ)))
        return Fallback::Arguments;
    if (!checked_memory(m))
        return Fallback::Tracing;
    const unsigned stride = polygon ? 16 : hex ? 28 : 24;
    const auto size = stride * count;
    if (!words(m, source, size) || !words(m, screen, 0x38))
        return Fallback::Source;
    if (!words(m, scratch, size) || overlaps(source, size, scratch, size) ||
        overlaps(screen, 0x38, scratch, size))
        return Fallback::Destination;
    if (!polygon && (!words(m, sp - 8, 8) || overlaps(sp - 8, 8, source, size) ||
                     overlaps(sp - 8, 8, screen, 0x38) || overlaps(sp - 8, 8, scratch, size)))
        return Fallback::Destination;
    const auto cost = ordinary_cost(path, hex, count);
    if (!path.fits(c, cost))
        return Fallback::Budget;

    // Use the same math helpers and operand order as the translated SH-4.
    // Compute into a private register bank so a miss on the very last
    // vertex can still fall back at the original entry with no guest writes.
    sh4::Ctx work = c;
    auto& fr = work.fr;
    for (unsigned i = 0; i < 4; ++i) fr[4 + i] = u2f(m.read32(screen + 4 * i));
    const auto far_limit = u2f(m.read32(screen + 0x30));
    const auto near_limit = u2f(m.read32(screen + 0x34));
    if (polygon) {
        fr[11] = far_limit;
        fr[10] = near_limit;
    } else {
        fr[8] = fr[4];
        fr[9] = fr[5];
    }
    for (unsigned i = 0; i < count; ++i) {
        const auto src = source + stride * i;
        fr[0] = u2f(m.read32(src));
        fr[1] = u2f(m.read32(src + 4));
        fr[2] = u2f(m.read32(src + 8));
        fr[3] = 1.0f;
        fp::ftrv(work, 0);
        const auto depth = fp::neg(fr[2]);
        if (fp::gt(depth, far_limit) || !fp::gt(depth, near_limit))
            return Fallback::Arguments;
        fr[3] = fp::div(fr[3], depth);
        const auto x = fp::mul(fr[0], fr[polygon ? 4 : 8]);
        const auto y = fp::mul(fr[1], fr[polygon ? 5 : 9]);
        fr[0] = fp::add(fp::mul(y, fr[3]), fr[7]);
        fr[1] = fp::add(fp::mul(x, fr[3]), fr[6]);
        // The SDK stores the projected vertices backwards. Packed colors
        // are data, including any bit patterns that would be signaling NaNs.
        auto* dst = out.words[i];
        if (hex)
            *dst++ = m.read32(src + 24);
        if (!polygon) {
            fr[10] = u2f(m.read32(src + 12));
            fr[5] = u2f(m.read32(src + 16));
            fr[4] = u2f(m.read32(src + 20));
            *dst++ = f2u(fr[4]);
            *dst++ = f2u(fr[5]);
            fr[2] = fr[10];
        } else {
            fr[9] = u2f(m.read32(src + 12));
            fr[2] = fr[9];
        }
        *dst++ = f2u(fr[2]);
        *dst++ = f2u(fr[3]);
        *dst++ = f2u(fr[0]);
        *dst = f2u(fr[1]);
    }
    out.cycles = cost;
    out.count = count;
    out.scratch = scratch;
    out.stride = stride;
    out.sp = sp;
    out.screen = screen;
    std::memcpy(out.fr, fr, sizeof out.fr);
    return Fallback::None;
}

void apply_projection(sh4::Ctx& c, Memory& m, const Projection& p) noexcept {
    if (p.stride != 16) {
        m.write32(p.sp - 4, f2u(c.fr[13]));
        m.write32(p.sp - 8, f2u(c.fr[12]));
    }
    for (unsigned i = 0; i < p.count; ++i) {
        const auto dst = p.scratch + i * p.stride;
        const auto* v = p.words[i];
        if (p.stride == 28) {
            for (unsigned j = 7; j > 0; --j) m.write32(dst + (j - 1) * 4, v[j - 1]);
        } else {
            // Predecrement pair stores write the low address first.
            for (unsigned j = p.stride / 4; j > 0; j -= 2) {
                m.write32(dst + (j - 2) * 4, v[j - 2]);
                m.write32(dst + (j - 1) * 4, v[j - 1]);
            }
        }
    }
    std::memcpy(c.fr, p.fr, sizeof p.fr);
    c.r[0] = 0;
    c.r[1] = p.screen + 0x34;
    if (p.stride == 28)
        c.r[3] = p.words[p.count - 1][0];
    c.r[4] += p.stride * p.count;
    c.r[5] = 0;
    c.r[6] = p.scratch + p.stride * (p.count + 1);
    c.t = 1;
    c.cycles += p.cycles;
}

}  // namespace dream::native::ninja::detail
