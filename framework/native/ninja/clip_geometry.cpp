#include "native/ninja/clip_geometry.h"

#include <cmath>
#include <cstring>
#include <new>

#include "dream/runtime/sh4/ops.h"

#include "native/ninja/draw_internal.h"
#include "native/ninja/projection.h"

namespace dream::native::ninja {
namespace {

using sh4::f2u;
using sh4::u2f;
namespace fp = sh4::fp;
using Word = std::uint32_t;
using Packet = std::array<Word, 8>;

struct Screen {
    float scale_x, scale_y, ox, oy, inverse_x, inverse_y, near_z, near_q;
};

struct Point {
    float x, y, z;
};

float lerp(float a, float b, float t) noexcept {
    return fp::fmac(t, fp::sub(b, a), a);
}

Word color(Word a, Word b, float t) noexcept {
    Word result = 0;
    for (unsigned shift = 0; shift < 32; shift += 8) {
        const auto first = fp::from_i32<float>((a >> shift) & 255);
        const auto last = fp::from_i32<float>((b >> shift) & 255);
        result |= fp::ftrc(lerp(first, last, t)) << shift;
    }
    return result;
}

// The intersection routine uses reconstructed eye-space coordinates. In
// particular, do not interpolate the projected X/Y or use the original Z.
bool reconstruct(const Screen& s, const Packet& v, Point& point) noexcept {
    const auto q = u2f(v[3]);
    if (fp::eq(q, 0.0f))
        return false;
    const auto z = fp::div(1.0f, q);
    const auto x = fp::mul(fp::mul(fp::sub(u2f(v[1]), s.ox), z), s.inverse_x);
    const auto y = fp::mul(fp::mul(fp::sub(u2f(v[2]), s.oy), z), s.inverse_y);
    point = {x, y, z};
    return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
}

bool clip_triangle(const Screen& s, const std::array<Packet, 3>& v, Strip format,
                   std::vector<Packet>& out) noexcept {
    std::array<Point, 3> eye;
    for (unsigned i = 0; i < 3; ++i)
        if (!reconstruct(s, v[i], eye[i]))
            return false;

    // Visit AB, BC, CA. The inner test compares Z, not 1/Z. The two
    // comparisons need not be complements at a rounding boundary.
    std::array<Packet, 4> ring;
    unsigned size = 0;
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned j = (i + 1) % 3;
        const auto& a = eye[i];
        const auto& b = eye[j];
        const bool inside = fp::gt(b.z, s.near_z);
        if (fp::gt(a.z, s.near_z) != inside) {
            const auto t = fp::div(fp::sub(s.near_z, a.z), fp::sub(b.z, a.z));
            if (!(t >= 0 && t <= 1))
                return false;
            const auto x = fp::fmac(lerp(a.x, b.x, t), fp::mul(s.scale_x, s.near_q), s.ox);
            const auto y = fp::fmac(lerp(a.y, b.y, t), fp::mul(s.scale_y, s.near_q), s.oy);
            if (!std::isfinite(x) || !std::isfinite(y))
                return false;
            Packet p{detail::kContinue, f2u(x), f2u(y), f2u(s.near_q)};
            if (format != Strip::Polygon) {
                p[4] = f2u(lerp(u2f(v[i][4]), u2f(v[j][4]), t));
                p[5] = f2u(lerp(u2f(v[i][5]), u2f(v[j][5]), t));
            }
            p[6] = color(v[i][6], v[j][6], t);
            if (format == Strip::TextureHEx)
                p[7] = color(v[i][7], v[j][7], t);
            ring[size++] = p;
        }
        if (inside)
            ring[size++] = v[j];
    }
    if (size < 3)
        return false;
    // A quadrilateral must be sent as a strip, not in perimeter order.
    out.push_back(ring[0]);
    out.push_back(ring[1]);
    if (size == 4)
        out.push_back(ring[3]);
    ring[2][0] = detail::kEnd;
    out.push_back(ring[2]);
    return true;
}

}  // namespace

bool clip_geometry(Memory& m, Word scratch, Word screen, Strip format, Word count,
                   std::vector<Packet>& out) noexcept {
    out.clear();
    auto* dc = detail::checked_memory(m);
    const unsigned fields = format == Strip::Polygon ? 4 : format == Strip::TextureEx ? 6 : 7;
    if (!dc || format > Strip::TextureHEx || count < 3 || count > detail::Projection::capacity ||
        !detail::words(m, screen, 0x38) || !detail::words(m, scratch, count * fields * 4))
        return false;
    const auto peek = [dc](Word address) {
        Word word;
        std::memcpy(&word, dc->ram() + (address & (mem::DcMemory::kRamSize - 1)), 4);
        return word;
    };
    const auto near_z = u2f(peek(screen + 0x34));
    if (!std::isfinite(near_z) || !fp::gt(near_z, 0.0f))
        return false;
    const Screen s{u2f(peek(screen)),
                   u2f(peek(screen + 4)),
                   u2f(peek(screen + 8)),
                   u2f(peek(screen + 12)),
                   u2f(peek(screen + 16)),
                   u2f(peek(screen + 20)),
                   near_z,
                   fp::div(1.0f, near_z)};
    if (!std::isfinite(s.near_q) || !fp::gt(s.near_q, 0.0f))
        return false;
    // At most one quad per source triangle. No allocation during clipping.
    try {
        out.reserve(4 * (count - 2));
    } catch (const std::bad_alloc&) {
        return false;
    }
    const auto vertex = [&](unsigned i) {
        const auto at = [&](unsigned j) { return peek(scratch + 4 * ((i + 1) * fields - 1 - j)); };
        return Packet{detail::kContinue,
                      at(0),
                      at(1),
                      at(2),
                      fields > 4 ? at(3) : 0,
                      fields > 4 ? at(4) : 0,
                      at(fields == 4 ? 3 : 5),
                      fields == 7 ? at(6) : 0};
    };
    const auto visible = [&](const Packet& v) {
        const auto q = u2f(v[3]);
        return fp::gt(q, 0.0f) && fp::gt(s.near_q, q);
    };
    std::array<Packet, 3> v{vertex(0), vertex(1), {}};
    bool pending = false;
    for (unsigned i = 2; i < count; ++i) {
        v[2] = vertex(i);
        const unsigned inside = visible(v[0]) + visible(v[1]) + visible(v[2]);
        if (inside == 3) {
            if (!pending)
                out.push_back(v[0]);
            out.push_back(v[1]);
            pending = true;
        } else {
            if (pending) {
                out.push_back(v[1]);
                out.back()[0] = detail::kEnd;
                pending = false;
            }
            if (inside && !clip_triangle(s, v, format, out)) {
                out.clear();
                return false;
            }
        }
        v[0] = v[1];
        v[1] = v[2];
    }
    if (pending) {
        out.push_back(v[2]);
        out.back()[0] = detail::kEnd;
    }
    return true;
}

}  // namespace dream::native::ninja
