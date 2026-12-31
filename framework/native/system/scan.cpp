#include "native/system/scan.h"

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/sdk.h"

#include "native/timing.h"

namespace dream::native::system {
namespace {

constexpr unsigned kSlots = 16;
constexpr unsigned kStride = 8;  // callback and argument
constexpr unsigned kGroupBytes = kSlots * kStride;
constexpr unsigned kTableBytes = 5 * kGroupBytes;

// Prologue, 16 taken loop tests + empty slot bodies, final test and RTS.
// The first back-edge poll is at +12, the last at +432 or +342.
constexpr timing::Path kIndexed{7, kSlots * (4 + 1 + 17 + 2 + 4), 4, 7};
constexpr timing::Path kFixed{7, kSlots * (4 + 1 + 11 + 2 + 4), 4, 7};
static_assert(kIndexed.total() == 466 && kFixed.total() == 370);

bool valid_ranges(const Memory& m, std::uint32_t base, std::uint32_t frame, unsigned size) {
    if (((base | frame) & 3u) || !m.stable_poll_address(base, kTableBytes) ||
        !m.stable_poll_address(frame, size))
        return false;

    // The prologue and loop both write to the stack before checking callbacks.
    // Pre-reading those slots is safe only when even mirrored addresses are disjoint.
    base &= mem::DcMemory::kRamSize - 1;
    frame &= mem::DcMemory::kRamSize - 1;
    return frame + size <= base || base + kTableBytes <= frame;
}

}  // namespace

bool try_empty_scan(sh4::Ctx& c, Memory& m, std::uint32_t table_base, ScanKind kind) noexcept {
    const sdk::Attempt attempt(sdk::Module::System);
    const bool indexed = kind == ScanKind::Task02;
    const auto& cost = indexed ? kIndexed : kFixed;
    if (!sdk::enabled(sdk::Module::System) || !cost.fits(c))
        return false;
    if (indexed ? c.r[4] > 2 : (kind != ScanKind::Task3 && kind != ScanKind::Task4))
        return false;

    const unsigned size = indexed ? 20 : 16;
    const auto frame = c.r[15] - size;
    if (!valid_ranges(m, table_base, frame, size))
        return false;
    const auto* dc = dynamic_cast<const mem::DcMemory*>(&m);
    if (!dc || dc->tracing_writes())
        return false;

    const auto group = indexed ? c.r[4] : (kind == ScanKind::Task3 ? 3u : 4u);
    const auto table = table_base + group * kGroupBytes;
    for (unsigned i = 0; i < kSlots; ++i) {
        if (m.read32(table + i * kStride))
            return false;
    }

    // No callback, alias, observer or event can read an intermediate value.
    // Keep the first-touch order of all stack words for rollback, even if
    // their final values already match RAM. Charge all sixteen iterations.
    m.write32(c.r[15] - 4, c.pr);
    if (indexed)
        m.write32(frame + 12, c.r[4]);
    m.write32(frame, 0);
    m.write32(frame + 4, kSlots);
    m.write32(frame + 8, table + (kSlots - 1) * kStride);
    c.r[0] = 0;
    c.r[1] = c.r[2] = c.r[3] = kSlots;
    c.t = 1;
    c.cycles += cost.total();
    return attempt.finish(true);
}

}  // namespace dream::native::system
