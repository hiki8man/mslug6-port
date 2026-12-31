#include "native/audio.h"

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/sh4/ops.h"

#include "native/sdk.h"

namespace dream::native::audio {
namespace {

bool finish(Fallback* reason, Fallback result) noexcept {
    if (reason)
        *reason = result;
    return sdk::record(sdk::Module::Audio, result == Fallback::None);
}

bool words(const Memory& m, std::uint32_t address, unsigned size) noexcept {
    return !(address & 3u) && m.stable_poll_address(address, size);
}

// Validated spans never straddle the end of a RAM mirror.
bool overlaps(std::uint32_t a, unsigned asize, std::uint32_t b, unsigned bsize) noexcept {
    a &= mem::DcMemory::kRamSize - 1;
    b &= mem::DcMemory::kRamSize - 1;
    return a < b + bsize && b < a + asize;
}

template <unsigned Bit>
bool stream_flag(sh4::Ctx& c, Memory& m, const timing::Path& path, Fallback* reason) noexcept {
    static_assert(Bit < 2);
    if (!sdk::enabled(sdk::Module::Audio))
        return finish(reason, Fallback::Disabled);
    if (path.size() != 2 || !path.fits(c))
        return finish(reason, Fallback::Budget);
    auto* dc = dynamic_cast<mem::DcMemory*>(&m);
    if (!dc || m.journaling || dc->tracing_writes())
        return finish(reason, Fallback::Tracing);
    if (!m.stable_poll_address(c.r[4], 2) || !words(m, c.r[15] - 4, 4))
        return finish(reason, Fallback::Arguments);

    // Saving PR must precede the status load, even if the two addresses alias.
    c.r[15] -= 4;
    m.write32(c.r[15], c.pr);
    c.t = 0;
    c.cycles += path[0];
    c.r[0] = c.r[4] = (m.read8(c.r[4] + 1) >> Bit) & 1u;
    c.pr = m.read32(c.r[15]);
    c.r[15] += 4;
    c.cycles += path[1];
    return finish(reason, Fallback::None);
}

}  // namespace

bool adxt_get_stat(sh4::Ctx& c, Memory& m, const timing::Path& path, Fallback* reason) noexcept {
    if (!sdk::enabled(sdk::Module::Audio))
        return finish(reason, Fallback::Disabled);
    if (path.size() != 1 || !path.fits(c))
        return finish(reason, Fallback::Budget);
    if (!m.stable_poll_address(c.r[4], 2))
        return finish(reason, Fallback::Arguments);
    c.cycles += path[0];
    c.r[0] = static_cast<std::uint32_t>(static_cast<std::int8_t>(m.read8(c.r[4] + 1)));
    return finish(reason, Fallback::None);
}

bool stream_flag_01(sh4::Ctx& c, Memory& m, const timing::Path& path, Fallback* reason) noexcept {
    return stream_flag<0>(c, m, path, reason);
}

bool stream_flag_02(sh4::Ctx& c, Memory& m, const timing::Path& path, Fallback* reason) noexcept {
    return stream_flag<1>(c, m, path, reason);
}

bool prepare_command(sh4::Ctx& c, Memory& m, CommandBinding binding, const timing::Path& path,
                     Fallback* reason) noexcept {
    if (!sdk::enabled(sdk::Module::Audio))
        return finish(reason, Fallback::Disabled);
    // Reserve the longer of the two cursor paths through the copy delay slot.
    // The caller still charges path[5] in the original tail.
    if (path.size() != 6 || !path.fits(c, path.total() - (path[3] < path[4] ? path[3] : path[4])))
        return finish(reason, Fallback::Budget);
    auto* dc = dynamic_cast<mem::DcMemory*>(&m);
    if (!dc || m.journaling || dc->tracing_writes())
        return finish(reason, Fallback::Tracing);

    constexpr unsigned frame = 20;
    constexpr unsigned stride = 32;
    constexpr unsigned payload = 20;
    const auto sp = c.r[15] - frame;
    const auto src = c.r[4];
    if (!words(m, binding.state_ptr, 4) || !words(m, src, payload) || !words(m, sp, frame) ||
        (binding.copy_entry & 1u) || !m.stable_poll_address(binding.copy_entry, 2))
        return finish(reason, Fallback::Arguments);

    // These checks only inspect stable, unobserved RAM. The frame must not
    // overwrite the metadata we inspected, even via another physical alias.
    const auto checked = m.read32(binding.state_ptr);
    if (!checked)
        return finish(reason, Fallback::Uninitialized);
    if (!words(m, checked, 32) || overlaps(sp, frame, binding.state_ptr, 4) ||
        overlaps(sp, frame, checked, 32) || overlaps(sp, frame, src, payload))
        return finish(reason, Fallback::Arguments);
    const auto count = m.read32(checked + 24);
    const auto capacity = m.read32(checked + 20);
    if (count == 256)
        return finish(reason, Fallback::Full);
    const auto cursor = m.read32(checked + 28);
    const auto ring = m.read32(checked + 16);
    if (!capacity || capacity > 256 || count >= capacity || cursor >= capacity ||
        !words(m, ring, capacity * stride))
        return finish(reason, Fallback::Arguments);
    const auto slot = ring + cursor * stride;
    if (overlaps(slot, stride, sp, frame) || overlaps(slot, stride, src, payload) ||
        overlaps(slot, stride, checked, 32) || overlaps(slot, stride, binding.state_ptr, 4))
        return finish(reason, Fallback::Arguments);

    const auto sr = sh4::read_sr(c);
    m.write32(sp + 16, c.r[14]);
    m.write32(sp + 12, c.r[13]);
    m.write32(sp + 8, c.r[12]);
    m.write32(sp + 4, c.pr);
    m.write32(sp, (sr & sh4::SR_IMASK) >> 4);
    c.r[15] = sp;
    c.r[0] = sr | sh4::SR_IMASK;
    // Changing the mask forces a poll at the next original safe point.
    sh4::write_sr(c, c.r[0]);
    const auto work = m.read32(binding.state_ptr);
    c.cycles += path[0];
    c.r[14] = work + 8;
    c.r[7] = m.read32(work + 24);
    c.cycles += path[1];
    c.r[5] = m.read32(work + 20);

    // Preserve both stores on wrap and use the bus for rollback tracking.
    const auto index = m.read32(work + 28);
    m.write32(work + 28, index + 1);
    c.r[12] = m.read32(work + 16) + index * stride;
    c.t = m.read32(work + 28) == c.r[5];
    c.cycles += path[2];
    if (c.t) {
        m.write32(work + 28, 0);
        c.cycles += path[4];
    } else {
        c.cycles += path[3];
    }
    c.r[6] = c.r[13] = 0;
    c.r[3] = binding.copy_entry;
    m.write32(c.r[12], 1);
    c.r[1] = c.r[12] + 8;
    c.r[2] = src;
    return finish(reason, Fallback::None);
}

}  // namespace dream::native::audio
