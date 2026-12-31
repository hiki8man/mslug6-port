#include "native/system/fiber.h"

#include <cstring>

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/mem/write_watch.h"
#include "dream/runtime/sh4/ops.h"

#include "native/sdk.h"
#include "native/timing.h"

namespace dream::native::system {
namespace {

constexpr timing::Path kSave{91, 23};
constexpr timing::Path kRestore{8, 23, 62};
constexpr unsigned kOffset = 128;
constexpr unsigned kBytes = 256;
using mem::DcMemory;

DcMemory* checked_ram(const sh4::Ctx& c, Memory& m) noexcept {
    if ((c.gbr & 3u) || c.r[0] != c.gbr + kOffset ||
        !m.stable_poll_address(c.gbr, kOffset + kBytes) || !m.fast_writes_enabled())
        return nullptr;
#ifdef DREAM_DEV_INTERPRETER
    if (m.observer)
        return nullptr;
#endif
    auto* dc = dynamic_cast<DcMemory*>(&m);
    return dc && !dc->tracing_writes() ? dc : nullptr;
}

}  // namespace

bool try_save_fiber(sh4::Ctx& c, Memory& m) noexcept {
    const sdk::Attempt attempt(sdk::Module::Fiber);
    if (!sdk::enabled(sdk::Module::Fiber) || !kSave.fits(c))
        return false;
    auto* dc = checked_ram(c, m);
    if (!dc || m.read32(c.gbr + 4) != c.r[0] + kBytes)
        return false;

    // MOVCA touches the whole image in ascending cache-line order before the
    // descending stores. All words, including the saved R0, are overwritten.
    const auto offset = c.r[0] & (DcMemory::kRamSize - 1);
    auto* dst = dc->ram() + offset;
    mem::WriteWatch::before(mem::Bank::Ram, dc->ram(), offset, kBytes);
    const std::uint32_t saved_r0 = m.read32(c.gbr + 20);
    const std::uint32_t control[] = {c.ssr, c.spc, c.gbr, c.mach, c.macl, c.pr, c.fpscr, c.fpul};
    std::memcpy(dst + 128, c.r_bank, 32);
    std::memcpy(dst + 160, &saved_r0, 4);
    std::memcpy(dst + 164, c.r + 1, 60);
    std::memcpy(dst + 224, control, sizeof(control));

    // Both banks end up in physical order. Between the two original FPSCR
    // writes there are only bitwise transfers and no event or call.
    c.r[1] = sh4::FPSCR_FR;
    c.r[2] = (c.fpscr & 0xffcfffffu) | sh4::FPSCR_FR;
    sh4::write_fpscr(c, c.r[2]);
    std::memcpy(dst, c.fr, 64);
    std::memcpy(dst + 64, c.xf, 64);
    c.cycles += kSave.total();
    return attempt.finish(true);
}

bool try_restore_fiber(sh4::Ctx& c, Memory& m) noexcept {
    const sdk::Attempt attempt(sdk::Module::Fiber);
    if (!sdk::enabled(sdk::Module::Fiber) || !kRestore.fits(c))
        return false;
    auto* dc = checked_ram(c, m);
    if (!dc)
        return false;

    const auto* src = dc->ram() + (c.r[0] & (DcMemory::kRamSize - 1));
    std::uint32_t control[8];
    std::memcpy(control, src + 224, sizeof(control));
    std::memcpy(c.r_bank, src + 128, 32);
    // The image copy of R0 is skipped. AOT reloads it through the new GBR.
    c.r[0] += kBytes;
    std::memcpy(c.r + 1, src + 164, 60);
    c.ssr = control[0];
    c.spc = control[1];
    c.gbr = control[2];
    c.mach = control[3];
    c.macl = control[4];
    c.pr = control[5];
    sh4::write_fpscr(c, control[6]);
    c.fpul = control[7];
    const bool bank1 = (c.fpscr & sh4::FPSCR_FR) != 0;
    std::memcpy(c.fr, bank1 ? src : src + 64, 64);
    std::memcpy(c.xf, bank1 ? src + 64 : src, 64);
    c.cycles += kRestore.total();
    return attempt.finish(true);
}

}  // namespace dream::native::system
