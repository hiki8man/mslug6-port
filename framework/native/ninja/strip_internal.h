#pragma once

#include <cstring>

#include "dream/runtime/mem/dc_memory.h"

#include "native/ninja.h"
#include "native/sdk.h"

namespace dream::native::ninja::detail {

inline bool finish(Fallback* reason, Fallback value) noexcept {
    if (reason)
        *reason = value;
    return sdk::record(sdk::Module::Ninja, value == Fallback::None);
}

constexpr std::uint32_t kContinue = 0xe0000000u;
constexpr std::uint32_t kEnd = 0xf0000000u;

// Validate before multiplying by the source stride or subtracting the last vertex.
// Each output takes one 32-byte burst. The largest source vertex takes 28 bytes.
constexpr bool valid_strip_count(unsigned count) noexcept {
    return count >= 3 && count <= mem::DcMemory::kRamSize / 32;
}

constexpr std::uint64_t vertex_cycles(unsigned count, std::uint64_t load, std::uint64_t taken,
                                      std::uint64_t store) noexcept {
    return count * load + taken + (count - 1) * store;
}

template <unsigned Words, unsigned Fixed = 0>
void emit_run(sh4::Ctx& c, mem::DcMemory& dc, std::uint32_t first, std::uint64_t load,
              std::uint64_t taken, std::uint64_t store, unsigned count = Fixed) noexcept {
    static_assert(Words == 4 || Words == 6 || Words == 7);
    const unsigned vertices = Fixed ? Fixed : count;
    constexpr bool polygon = Words == 4;
    constexpr unsigned stride = Words * 4;
    // Stage one complete vertex before each burst. A flush may alias the next input.
    const auto* input = dc.ram() + (c.r[2] & (mem::DcMemory::kRamSize - 1));
    const auto stage = [&](unsigned i) {
        if (i)
            c.cycles += store;  // previous non-final vertex, after its PREF
        std::memcpy(c.r + 4, input + i * stride, stride);
        c.r[2] += stride;
        c.r[1] = vertices - 1 - i;
        c.t = c.r[1] == 0;
        c.cycles += load + (c.t ? taken : 0u);
        c.r[3] = c.t ? kEnd : kContinue;
        c.r[0] = first + 32 * i;
        return c.r + 3;
    };
    if (dc.try_vertex_run<Words, false>(first, vertices, stage))
        return;
    const auto prepare = [&](unsigned i) {
        stage(i);
        // Ex and polygon retain SQ word 7. Polygon skips UV at words 4 and 5,
        // placing its color at word 6. Retained words are local to each queue.
        for (unsigned j = Words + 1; j > 0; --j) {
            const auto index = j - 1;
            const auto slot = polygon && index == 4 ? 6u : index;
            dc.sq_write32(c.r[0] + 4 * slot, c.r[3 + index]);
        }
    };
    if (dc.try_sq_ram_run(first, vertices, prepare))
        return;
    for (unsigned i = 0; i < vertices; ++i) {
        prepare(i);
        dc.sq_flush(c.r[0]);
    }
}

// Keep common triangles and quads specialized. A longer strip still has one
// final vertex, even when its SQ destinations were validated in several batches.
template <unsigned Words>
void emit_vertices(sh4::Ctx& c, mem::DcMemory& dc, std::uint32_t first, unsigned count,
                   std::uint64_t load, std::uint64_t taken, std::uint64_t store) noexcept {
    if (count == 4)
        emit_run<Words, 4>(c, dc, first, load, taken, store);
    else if (count == 3)
        emit_run<Words, 3>(c, dc, first, load, taken, store);
    else
        emit_run<Words>(c, dc, first, load, taken, store, count);
}

}  // namespace dream::native::ninja::detail
