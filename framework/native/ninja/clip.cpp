#include "native/ninja/clip.h"

#include <array>
#include <vector>

#include "dream/runtime/sh4/ops.h"

#include "native/ninja/clip_geometry.h"
#include "native/ninja/draw_internal.h"
#include "native/ninja/projection.h"

namespace dream::native::ninja {
namespace {
namespace fp = sh4::fp;
using sh4::f2u;
using sh4::u2f;

// Once execution has reached this child, the original parent has already
// performed projection and sent the header. Never reissue or rewind either.
Fallback reject_strip(sh4::Ctx& c, Memory& m, const timing::Path& path, unsigned screen,
                      Strip format) noexcept {
    const unsigned src = c.r[4], count = c.r[5], dst = c.r[6], sp = c.r[15];
    if (format > Strip::TextureHEx || count < 3 || count > detail::Projection::capacity ||
        path.size() != 10 || (c.fpscr & (sh4::FPSCR_PR | sh4::FPSCR_SZ)))
        return Fallback::Arguments;
    if (!detail::checked_memory(m))
        return Fallback::Tracing;
    const unsigned stride = format == Strip::Polygon ? 16 : format == Strip::TextureEx ? 24 : 28;
    if (!detail::words(m, src, count * stride) || !detail::words(m, screen, 0x38))
        return Fallback::Source;
    constexpr unsigned frame = 44;
    const auto touches_stack = [sp](unsigned addr, unsigned size) {
        const auto start = (sp - frame) & (mem::DcMemory::kRamSize - 1);
        addr &= mem::DcMemory::kRamSize - 1;
        return addr < start + frame && start < addr + size;
    };
    if ((dst & 0xfc00001fu) != 0xe0000000u || !detail::words(m, sp - frame, frame) ||
        touches_stack(src, count * stride) || touches_stack(screen, 0x38))
        return Fallback::Destination;

    const auto plane = u2f(m.read32(screen + 0x34));
    if (!fp::gt(plane, 0.f) || f2u(plane) >= 0x7f800000u)
        return Fallback::Source;
    const auto limit = fp::div(1.f, plane);
    auto* trace = pvr::DrawTrace::current();
    std::array<float, detail::Projection::capacity> q;
    std::array<bool, detail::Projection::capacity> positive;
    for (unsigned i = 0; i < count; ++i) {
        const auto bits = m.read32(src + stride * (i + 1) - 12);
        // Negative infinity occurs at zero depth. NaNs stay on the original path.
        if ((bits & 0x7fffffffu) > 0x7f800000u)
            return Fallback::Source;
        q[i] = u2f(bits);
        positive[i] = fp::gt(q[i], 0.f);
        if (positive[i] && fp::gt(limit, q[i])) {
            if (trace) {
                std::vector<std::array<std::uint32_t, 8>> vertices;
                if (clip_geometry(m, src, screen, format, count, vertices))
                    trace->clipped(dst - 32, vertices);
            }
            return Fallback::Arguments;
        }
    }
    if (trace)
        trace->clipped(dst - 32, {});
    if (!sdk::enabled(sdk::Module::Ninja))
        return Fallback::Disabled;

    // The reviewed loops retest A before B/C. Each sign selects a different
    // branch penalty, even for two triangles that share both edge vertices.
    std::uint64_t cost = path[0];
    for (unsigned i = 2; i < count; ++i) {
        cost += std::uint64_t{path[1]} + path[2 + positive[i - 2]] + path[4 + positive[i - 1]] +
                path[6 + positive[i]] + path[i + 1 == count ? 9 : 8];
    }
    if (!path.fits(c, cost))
        return Fallback::Budget;

    // Preserve the complete spill frame, including intermediate writes to
    // the local pointer, for rollback and write hashing. The saved registers
    // are restored unchanged and no SQ word is modified by this path.
    for (unsigned i = 0; i < 7; ++i) m.write32(sp - 4 * (i + 1), c.r[14 - i]);
    m.write32(sp - 32, f2u(c.fr[15]));
    m.write32(sp - 36, c.pr);
    m.write32(sp - 40, count);
    for (unsigned i = 2; i <= count; ++i) m.write32(sp - frame, src + i * stride);
    c.r[0] = dst;
    c.r[2] = count;
    c.r[3] = src + count * stride;
    c.r[4] = 1;
    c.fr[2] = q[count - 1];
    c.fr[3] = 0.f;
    c.fr[4] = q[count - 3];
    c.t = true;
    c.cycles += cost;
    return Fallback::None;
}
}  // namespace

bool clip_3d(sh4::Ctx& c, Memory& m, const timing::Path& path, std::uint32_t screen, Strip format,
             Fallback* reason) noexcept {
    return detail::finish(reason, reject_strip(c, m, path, screen, format));
}

}  // namespace dream::native::ninja
