#include "native/movstr.h"

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/sdk.h"

#include "native/timing.h"

namespace dream::native {

bool try_movstr(sh4::Ctx& c, Memory& m, std::uint32_t table, bool odd) noexcept {
    const sdk::Attempt attempt(sdk::Module::Shc);
    const auto bytes = c.r[0];
    if (!sdk::enabled(sdk::Module::Shc) || !bytes || bytes > 64 || (bytes & 7u) != (odd ? 4u : 0u))
        return false;

    // JMP with the first load in its delay slot, pairs of MOV.L, final store, RTS.
    constexpr timing::Path cost{8, 2, 1, 3};
    const auto cycles = cost[0] + (bytes / 4 - 1) * cost[1] + cost[2] + cost[3];
    if (!cost.fits(c, cycles))
        return false;
    const auto dst = c.r[1], src = c.r[2], frame = c.r[15] - 4;
    if (((dst | src | frame | table) & 3u) || !m.stable_poll_address(dst, bytes) ||
        !m.stable_poll_address(src, bytes) || !m.stable_poll_address(frame, 4) ||
        !m.stable_poll_address(table, bytes + 4))
        return false;
    const auto* dc = dynamic_cast<const mem::DcMemory*>(&m);
    if (!dc || dc->tracing_writes())
        return false;

    // The push precedes the table read. If it could replace the selected target
    // through any RAM mirror we cannot validate the jump before committing.
    const auto slot = table + bytes;
    const auto target = table - 2 - bytes;
    if (((slot ^ frame) & (mem::DcMemory::kRamSize - 1)) == 0 || m.read32(slot) != target)
        return false;

    c.r[15] = frame;
    m.write32(frame, c.r[3]);
    c.r[3] = target;
    auto off = bytes - 4;
    c.r[0] = off;
    c.cycles += cost[0];
    // Load the next word before storing the previous one. R0 and R3 alternate.
    // This also handles overlapping mirrors and copies into the saved R3 slot.
    unsigned reg = odd ? 3u : 0u;
    c.r[reg] = m.read32(src + off);
    while (off) {
        c.r[reg ^ 3u] = m.read32(src + off - 4);
        m.write32(dst + off, c.r[reg]);
        c.cycles += cost[1];
        reg ^= 3u;
        off -= 4;
    }
    m.write32(dst, c.r[3]);
    c.cycles += cost[2] + cost[3];
    c.r[3] = m.read32(frame);
    c.r[15] += 4;
    return attempt.finish(true);
}

}  // namespace dream::native
