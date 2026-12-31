#include "native/kamui.h"

#include <bit>
#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"

#include "native/sdk.h"

namespace dream::native::kamui {
namespace {

void copy_to_vram(mem::DcMemory& dc, std::uint32_t offset, const std::uint8_t* src,
                  std::uint32_t bytes) noexcept {
    const auto end = offset + bytes;
    auto* const vram = dc.vram();
    dc.mark_vram_dirty_range(offset, end);
    mem::WriteWatch::before(mem::Bank::Vram, vram, offset, bytes);
#ifdef DREAM_NETPLAY
    // Ordinary guest stores notify the upload probe before writing each
    // aligned 64-byte chunk. The probe may inspect the preceding bytes.
    if (auto* log = mem::WriteWatch::current()) {
        for (auto pos = (offset + 63u) & ~63u; pos < end; pos += 64) {
            const auto count = pos - offset;
            if (count) {
                std::memcpy(vram + offset, src, count);
                src += count;
                offset = pos;
            }
            log->upload(pos);
        }
    }
#endif
    std::memcpy(vram + offset, src, end - offset);
}

}  // namespace

bool mem_copy(sh4::Ctx& c, Memory& m, const timing::Path& path) noexcept {
    const sdk::Attempt attempt(sdk::Module::Kamui);
    const auto dst = c.r[4], src = c.r[5], bytes = c.r[6];
    constexpr auto size = mem::DcMemory::kVramSize;
    const auto offset = dst & (size - 1);
    // Only the uncached 64-bit aperture is linear. Exclude wraparound,
    // the interleaved view, overlapping buffers and the zero-count DT loop.
    if (path.size() != 12 || !sdk::enabled(sdk::Module::Kamui) ||
        (dst & 0xff000000u) != 0xa4000000u || !bytes || bytes > size - offset ||
        !m.stable_poll_address(src, bytes))
        return false;
    auto* dc = dynamic_cast<mem::DcMemory*>(&m);
    if (!dc || dc->tracing_writes())
        return false;

    const auto combined = dst | src | bytes;
    const unsigned shift = std::countr_zero(combined | 8u);
    // FSCHG must switch to paired transfers, then restore the original SZ.
    if (shift == 3 && (c.fpscr & sh4::FPSCR_SZ))
        return false;
    const unsigned i = (3u - shift) * 3u;
    const auto cycles = path[i] + std::uint64_t{bytes >> shift} * path[i + 1] + path[i + 2];
    if (!path.fits(c, cycles))
        return false;

    const auto* data = dc->ram() + (src & (mem::DcMemory::kRamSize - 1));
    copy_to_vram(*dc, offset, data, bytes);
    // Preserve the final load including MOV.B/W sign extension and the
    // raw FR0/FR1 payload (paired FMOV never performs an FP conversion).
    if (shift == 3) {
        std::memcpy(c.fr, data + bytes - 8, 8);
        c.r[0] = combined;
    } else if (shift == 2) {
        std::memcpy(&c.r[0], data + bytes - 4, 4);
    } else if (shift == 1) {
        std::int16_t tail;
        std::memcpy(&tail, data + bytes - 2, 2);
        c.r[0] = static_cast<std::uint32_t>(tail);
    } else {
        c.r[0] = static_cast<std::uint32_t>(static_cast<std::int8_t>(data[bytes - 1]));
    }
    c.r[4] += bytes;
    c.r[5] += bytes;
    c.r[6] = 0;
    c.t = true;
    c.cycles += cycles;
    return attempt.finish(true);
}

}  // namespace dream::native::kamui
