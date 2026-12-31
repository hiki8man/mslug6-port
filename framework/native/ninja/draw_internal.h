#pragma once

#include <cstring>

#include "dream/runtime/pvr/draw_trace.h"

#include "native/ninja/context_detail.h"
#include "native/ninja/draw.h"
#include "native/ninja/strip_internal.h"

namespace dream::native::ninja::detail {

inline mem::DcMemory* checked_memory(Memory& m) noexcept {
    auto* dc = dynamic_cast<mem::DcMemory*>(&m);
    return dc && !m.journaling && !dc->tracing_writes() ? dc : nullptr;
}

// Read the two reviewed RAM indirections without a guest read, side effect or
// TLB lookup. This is intent only. The trace must still see the actual PREFs.
inline void trace_destination(Memory& m, std::uint32_t cell, unsigned offset, unsigned bursts,
                              const sh4::Ctx* input = nullptr, Strip format = Strip::Polygon,
                              bool header = true) noexcept {
    auto* trace = pvr::DrawTrace::current();
    if (!trace)
        return;
    auto* dc = checked_memory(m);
    if (!dc || !words(m, cell)) {
        if (trace->ninja())
            trace->cancel_destination();
        return;
    }
    const auto peek = [dc](std::uint32_t addr) {
        std::uint32_t word;
        std::memcpy(&word, dc->ram() + (addr & (mem::DcMemory::kRamSize - 1)), 4);
        return word;
    };
    const auto cursor = peek(cell) + offset;
    if (!words(m, cursor)) {
        if (trace->ninja())
            trace->cancel_destination();
        return;
    }
    const auto queue = peek(cursor);
    trace->event(pvr::DrawTrace::Destination, {queue, bursts});
    // Take the SDK arguments before a PREF can overwrite the next input.
    // No borrowed pointer crosses this call. An alias or a changed vertex
    // detected at submission invalidates the candidate, never the guest write.
    if (!trace->ninja() || !input || format > Strip::TextureHEx || bursts < unsigned(header))
        return;
    const auto n = bursts - unsigned(header);
    const auto stride = format == Strip::Polygon ? 16u : format == Strip::TextureEx ? 24u : 28u;
    if (n > 131072 || (n && !words(m, input->r[4], n * stride)))
        return;
    const auto* src = dc->ram() + (input->r[4] & (mem::DcMemory::kRamSize - 1));
    trace->bytes(pvr::DrawTrace::Inputs, {queue, stride, unsigned(header)},
                 std::as_bytes(std::span{src, n * stride}));
}

// Only compare mirrored words after checking their complete RAM ranges.
inline bool same_word(std::uint32_t a, std::uint32_t b) noexcept {
    return ((a ^ b) & (mem::DcMemory::kRamSize - 1)) == 0;
}

// All callers validate the ranges first. Compare physical RAM offsets so an
// alias in another guest segment cannot bypass the stack or cursor checks.
inline bool overlaps_ram(unsigned a, unsigned size, unsigned b, unsigned width = 4) noexcept {
    a &= mem::DcMemory::kRamSize - 1;
    b &= mem::DcMemory::kRamSize - 1;
    return a < b + width && b < a + size;
}

#if defined(_M_X64) || defined(__x86_64__)
// A preflighted, uninterrupted strip overwrites the same lanes in each SQ.
// Preserve the last two inputs before the consumer protects the destination.
// A source and a destination may share a page without sharing any bytes.
struct VertexTail {
    std::uint8_t data[2 * 28];
    VertexTail(const std::uint8_t* src, unsigned stride, unsigned count) noexcept {
        std::memcpy(data, src + (count - 2) * stride, 2 * stride);
    }
    void commit(mem::DcMemory& dc, const mem::DcMemory::SqRun& run, mem::DcMemory::StoreQueues& sq,
                unsigned first_vertex, unsigned stride, unsigned count) const noexcept {
        for (unsigned i = 0; i < 2; ++i) {
            auto& bank = sq[((first_vertex >> 5) + count - 2 + i) & 1];
            const auto* vertex = data + i * stride;
            bank[0] = i ? kEnd : kContinue;
            if (stride == 16) {
                std::memcpy(bank.data() + 1, vertex, 12);
                std::memcpy(bank.data() + 6, vertex + 12, 4);
            } else {
                std::memcpy(bank.data() + 1, vertex, stride);
            }
        }
        dc.commit_sq_run(run, sq);
    }
};
#endif

// Once a compound draw starts, no stage can fall back. These emitters are
// shared with the individual leaves and require a full preflight by the caller.
struct Color {
    std::uint64_t cycles;
    bool forced, conditional, suppress, set;
};

inline constexpr unsigned kOpaqueMask = 0x03efffff;
inline constexpr unsigned kOpaqueBits = 0x20000000;
inline std::uint32_t header_shading(std::uint32_t tsp, bool translucent) noexcept {
    return translucent ? tsp : (tsp & kOpaqueMask) | kOpaqueBits;
}

Color select_color(const timing::Path& path, std::uint32_t flags, std::uint32_t mode) noexcept;
void apply_color(sh4::Ctx& c, Memory& m, const Color& color, std::uint32_t context,
                 std::uint32_t control, std::uint32_t header) noexcept;
void emit_header(sh4::Ctx& c, mem::DcMemory& dc, VertexBindings bindings, bool textured,
                 bool translucent, std::uint32_t context, std::uint32_t queue,
                 std::uint32_t cost) noexcept;
void close_list(sh4::Ctx& c, Memory& m, std::uint32_t active, std::uint32_t cursor,
                std::uint32_t cost) noexcept;

}  // namespace dream::native::ninja::detail
