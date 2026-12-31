#include "native/adx.h"

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/sh4/ops.h"

#include "native/sdk.h"

namespace dream::native::audio {
namespace {

namespace fp = sh4::fp;
using Word = std::uint32_t;
constexpr unsigned kPairs = 16;
constexpr unsigned kTableBytes = 256 * sizeof(float);
constexpr unsigned kOutputBytes = 4 * kPairs;

bool overlaps(Word a, unsigned size_a, Word b, unsigned size_b) noexcept {
    a &= mem::DcMemory::kRamSize - 1;
    b &= mem::DcMemory::kRamSize - 1;
    return a < b + size_b && b < a + size_a;
}

Fallback decode(sh4::Ctx& c, Memory& m, AdxChannel channel, AdxTables tables,
                const timing::Path& path) noexcept {
    if (!sdk::enabled(sdk::Module::Audio))
        return Fallback::Disabled;
    if (channel > AdxChannel::Right || (c.fpscr & (sh4::FPSCR_PR | sh4::FPSCR_SZ)) ||
        (c.fpscr & sh4::FPSCR_RM) > 1 || (c.sr & sh4::SR_FD))
        return Fallback::Arguments;
    // Avoid crossing even one of the 15 original back-edge polls. On a
    // miss the AOT loop runs from its first instruction and owns all IRQs.
    if (path.size() != 2 || !path[0] || path[1] > 1 ||
        !path.fits(c, std::uint64_t{kPairs} * path[0] + (kPairs - 1) * path[1]))
        return Fallback::Budget;
    const auto* dc = dynamic_cast<mem::DcMemory*>(&m);
    if (!dc || m.journaling || dc->tracing_writes())
        return Fallback::Tracing;
#ifdef DREAM_DEV_INTERPRETER
    if (m.observer)
        return Fallback::Tracing;
#endif

    const bool mono = channel == AdxChannel::Mono;
    const bool right = channel == AdxChannel::Right;
    auto& src = c.r[mono ? 13 : 10];
    auto& dst = c.r[right ? 12 : 6];
    const auto sp = c.r[15];
    const auto scale = c.fr[mono ? 10 : 6];
    if (c.r[4] == 0 || c.r[4] > 8192 || c.fpul != c.r[4] ||
        sh4::f2u(scale) != sh4::f2u(fp::from_i32<float>(c.fpul)) ||
        c.r[mono ? 11 : 9] != 2 * kPairs || (!mono && c.r[1] != 0))
        return Fallback::Arguments;

    // Validate all spans before touching any sample. Use physical offsets
    // for the overlap checks so cached and uncached RAM aliases agree.
    auto writable = [&](Word address, unsigned size) {
        return m.stable_poll_address(address, size) && !overlaps(address, size, src, kPairs) &&
               !overlaps(address, size, tables.high, kTableBytes) &&
               !overlaps(address, size, tables.low, kTableBytes);
    };
    if (((tables.high | tables.low) & 3) || (dst & 1) ||
        !m.stable_poll_address(tables.high, kTableBytes) ||
        !m.stable_poll_address(tables.low, kTableBytes) || !m.stable_poll_address(src, kPairs) ||
        !writable(dst, kOutputBytes))
        return Fallback::Arguments;
    if (mono &&
        ((sp & 3) || !writable(sp, 4) || overlaps(sp, 4, dst, kOutputBytes) || m.read32(sp) != 0))
        return Fallback::Arguments;

    const auto coeff1 = c.fr[mono ? 9 : 7];
    const auto coeff2 = c.fr[8];
    auto& latest = c.fr[mono ? 6 : right ? 10 : 9];
    auto& previous = c.fr[mono ? 7 : right ? 11 : 2];
    auto& index = c.r[mono ? 1 : 14];
    for (unsigned i = 0; i < kPairs; ++i) {
        // Keep the float histories, including when FTRC saturates. The
        // guest shifts the integer result by 16 only for the PCM stores.
        index = 4u * m.read8(src++);
        const float high = sh4::u2f(m.read32(tables.high + index));
        const float predict = fp::fmac(coeff1, latest, fp::mul(coeff2, previous));
        c.fr[5] = latest;
        previous = fp::fmac(scale, high, predict);
        m.write16(dst, static_cast<std::uint16_t>(fp::ftrc(previous) >> 16));
        const float low = sh4::u2f(m.read32(tables.low + index));
        const float next = fp::fmac(coeff1, previous, fp::mul(coeff2, latest));
        latest = fp::fmac(scale, low, next);
        c.fpul = fp::ftrc(latest);
        m.write16(dst + 2, static_cast<std::uint16_t>(c.fpul >> 16));
        dst += 4;
        c.cycles += path[0];
        if (i + 1 < kPairs)
            c.cycles += path[1];
        // In the mono layout the counter is a guest stack local. Keep
        // every delay-slot store on the bus for rollback write tracking.
        if (mono)
            m.write32(sp, 2 * (i + 1));
    }
    c.fr[0] = scale;
    c.fr[1] = previous;
    c.fr[3] = c.fr[4] = latest;
    c.r[0] = tables.low;
    c.r[mono ? 3 : 1] = 2 * kPairs;
    c.r[4] = static_cast<Word>(static_cast<std::int16_t>(c.fpul >> 16));
    c.t = 1;
    return Fallback::None;
}

}  // namespace

bool decode_adx_block(sh4::Ctx& c, Memory& m, AdxChannel channel, AdxTables tables,
                      const timing::Path& path, Fallback* reason) noexcept {
    const auto result = decode(c, m, channel, tables, path);
    if (reason)
        *reason = result;
    return sdk::record(sdk::Module::Audio, result == Fallback::None);
}

}  // namespace dream::native::audio
