#include "native/system/idle.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>

#include "dream/runtime/sdk.h"
#include "dream/runtime/sh4/ops.h"
#include "dream/runtime/system.h"

namespace dream::native::system {
namespace {

// Cycle charges in the continuation..RTE path. The two resumed RTS blocks
// are executed by the dispatcher at the end of the batch, not at its start.
constexpr unsigned kResume = 7 + 7;
constexpr unsigned kScan = 9 + 2 + 10 + 4 + 2 + 370 + 2 + 14 + 4 + 2;
constexpr unsigned kYield = 6 + 23 + 2 + 6 + 4 + 3 + 23 + 2 + 10 + 13;
constexpr unsigned kTimer = kScan + kYield;
constexpr unsigned kSwitch = kTimer + 6 + 11 + 31;
constexpr unsigned kSave = 91 + 23 + 26 + 11;
constexpr unsigned kRestore = 7 + 111 + 8 + 23 + 62 + 8;
constexpr unsigned kBody = kSwitch + kSave + kRestore;
static_assert(kTimer == 511 && kBody + 2 + kResume == 945);

using mem::DcMemory;
constexpr unsigned kMask = DcMemory::kRamSize - 1;
constexpr unsigned kTimerReg = sh4::Tmu::kBase + 12;

struct Range {
    std::uint32_t base;
    unsigned bytes;
};

// Include the saved stack, SQ backing, FPU and integer image. Check the
// physical offsets too, since P0/P1/P2 can alias the same RAM.
bool isolated(Memory& m, const IdlePath& p, std::uint32_t gbr, std::uint32_t handle) {
    const Range regions[] = {{gbr - 44, 44 + 384},   {p.table_base - 44, 44 + 5 * 128},
                             {p.current_task, 4},    {p.task_handles + 16, 4},
                             {p.switch_callback, 4}, {p.active_handle, 4},
                             {p.saved_sr, 8},        {handle, 4}};
    for (const auto& a : regions) {
        if ((a.base & 3u) || !m.stable_poll_address(a.base, a.bytes))
            return false;
        for (const auto& b : regions) {
            if (&a == &b)
                break;
            if ((a.base & kMask) < (b.base & kMask) + b.bytes &&
                (b.base & kMask) < (a.base & kMask) + a.bytes)
                return false;
        }
    }
    return true;
}

bool same_task(DcMemory& m, const IdlePath& p, const sh4::Ctx& c, std::uint32_t handle,
               std::uint32_t& queue) {
    const auto g = c.gbr;
    if (c.r[15] + 12 != g || !isolated(m, p, g, handle) || m.read32(g - 8) != 4 ||
        m.read32(p.current_task) != 4 || m.read32(handle) != g || m.read32(p.switch_callback) ||
        m.read32(p.table_base - 4) || m.read32(g) != g + 128 || m.read32(g + 4) != g + 384 ||
        m.read32(g + 12) != g + 64)
        return false;
    for (unsigned i = 0; i < 16; ++i)
        if (m.read32(p.table_base + 512 + i * 8))
            return false;
    queue = m.read32(g + 8);
    std::uint32_t offsets[2];
    return m.sq_maps_to_ram(queue, 2, offsets) && offsets[0] == (g & kMask) + 64 &&
           offsets[1] == (g & kMask) + 96;
}

// The switch saves both FP banks in a fixed order regardless of FPSCR.FR,
// followed by R0_BANK..R7_BANK, R0..R15 and the eight control words.
void save_image(DcMemory& m, const sh4::Ctx& c) {
    const auto offset = (c.gbr & kMask) + 128;
    auto* dst = m.ram() + offset;
    mem::WriteWatch::before(mem::Bank::Ram, m.ram(), offset, 256);
    const bool swapped = (c.fpscr & sh4::FPSCR_FR) != 0;
    std::memcpy(dst, swapped ? c.fr : c.xf, 64);
    std::memcpy(dst + 64, swapped ? c.xf : c.fr, 64);
    std::memcpy(dst + 128, c.r_bank, 32);
    std::memcpy(dst + 160, c.r, 64);
    const std::uint32_t control[] = {c.ssr, c.spc, c.gbr, c.mach, c.macl, c.pr, c.fpscr, c.fpul};
    std::memcpy(dst + 224, control, sizeof(control));
}

}  // namespace

bool try_idle_dispatch(const ReturnPath& path, const IdlePath& p, sh4::Ctx& c, Memory& memory,
                       std::uint32_t stop_pr, bool dispatch_observed) {
    const sdk::Attempt attempt(sdk::Module::System);
    if (p.counts)
        ++p.counts->attempts;
    // A two-cycle dispatch assumes the native dereference. Disabling helpers
    // restores a three-cycle guest call and invalidates the registered budget.
    if (p.deref_cycles == 2 && !sdk::enabled(sdk::Module::Helpers))
        return false;
    const unsigned body = kBody + p.deref_cycles;
    if (!sdk::enabled(sdk::Module::System) || !p.table_base ||
        (p.deref_cycles != 2 && p.deref_cycles != 3) || c.pr != path.entry_pc ||
        stop_pr == path.yield_resume || stop_pr == path.caller_resume || stop_pr == path.entry_pc ||
        c.next_event <= c.cycles || c.next_event - c.cycles <= body ||
        (c.sr & sh4::SR_IMASK) == sh4::SR_IMASK || (c.sr & ~0x700083f3u) ||
        (c.fpscr & ~0x003fffffu) || memory.journaling)
        return false;
#ifdef DREAM_DEV_INTERPRETER
    if (memory.observer)
        return false;
#endif
    static const bool tracing = std::getenv("DREAM_TRACE_GUEST") ||
                                std::getenv("DREAM_TRACE_RETURNS") ||
                                std::getenv("DREAM_TRACE_SWITCH") || std::getenv("DREAM_IRQ_PHASE");
    auto* sys = dynamic_cast<System*>(sh4::hooks());
    if (!sys || &sys->memory != &memory || &sys->ctx != &c || tracing || sys->nesting ||
        sys->advancing_for_device || sys->interpret_all || !sys->memory.on_device_access ||
        sys->memory.tracing_writes() || sys->sched.now() > c.cycles ||
        sys->intc.select(sh4::read_sr(c)))
        return false;
#ifdef DREAM_NETPLAY
    if (sys->vblank_pending())
        return false;
#endif
    auto& m = sys->memory;
    const auto deadline = std::min(c.next_event, sys->sched.next_deadline());
    if (deadline <= c.cycles || deadline - c.cycles <= body ||
        !m.stable_poll_address(p.task_handles, 20) || (p.task_handles & 3))
        return false;
    const auto handle = m.read32(p.task_handles + 16);
    std::uint32_t queue = 0;
    if (!same_task(m, p, c, handle, queue))
        return false;

    // No callback, device, IRQ or dispatch stop can observe an intermediate
    // iteration. Keep every PREF (including its UTLB hint, counters and draw
    // trace) and the last TMU0 read. No deadline means no reason to skip
    // unbounded work. The final RTE must re-poll after restoring SR.IMASK.
    const unsigned period = body + kResume;
    // Keep both queues in one minimum-size UTLB page when repeating. A
    // second-page lookup could change the hint for the first mapping.
    const bool batch = (!dispatch_observed || p.merge_dispatch) && deadline != sched::kNever &&
                       (queue & 1023u) <= 960;
    // A stale or artificially distant deadline must not monopolize the
    // dispatcher. Bound work per call, including both SQ writes per round.
    constexpr std::uint64_t kMaxExtra = 63;
    const auto extra = batch ? std::min(kMaxExtra, (deadline - c.cycles - body - 1) / period) : 0;
    const auto start = c.cycles + extra * period;
    const auto sp = c.r[15];
    const auto saved = c.sr & ~sh4::SR_T;
    const auto stamp = p.table_base - 44;
    // Capture the activity flag before the scan stack, and the entire
    // context before the active handle, in the original first-touch order.
    m.write32(p.table_base - 24, 0);
    m.write32(sp, 0);
    m.write32(sp - 4, path.entry_pc);
    m.write32(sp - 8, (saved >> 4) & 15);
    m.write32(sp - 12, 4);
    m.write32(sp - 16, c.r[8]);
    m.write32(sp - 20, path.caller_resume);
    m.write32(sp - 24, 4);
    m.write32(sp - 28, p.task_handles);
    m.write32(sp - 32, saved);
    m.write32(p.current_task, 4);
    c.cycles = start + kTimer;
    m.write32(stamp, ~m.read32(kTimerReg));
    m.write32(p.saved_sr, saved);
    m.write32(p.saved_sr + 4, handle);
    m.write32(c.gbr + 20, p.task_handles);
    sys->sched.advance_to(start + kSwitch);
    for (std::uint64_t i = 0; i <= extra; ++i) {
        m.sq_flush(queue);
        m.sq_flush(queue + 32);
    }
    // Both restore lanes read the RAM just flushed from the same queues.
    // The preflight rules out alternate UTLB mappings and overlapping slots.
    c.r[0] = p.task_handles;
    c.r[1] = sh4::SR_IMASK;
    c.r[2] = kTimerReg;
    c.r[3] = path.rte_pc - 0x1d8;
    c.r[4] = handle;
    c.r[8] = stamp;
    c.r[15] -= 24;
    c.sr = c.ssr = saved;
    c.t = 0;
    c.pc = c.spc = c.pr = path.yield_resume;
    save_image(m, c);
    m.write32(p.active_handle, handle);
    c.next_event = 0;
    c.cycles = start + body;
    if (p.counts) {
        ++p.counts->batches;
        p.counts->rounds += extra + 1;
        p.counts->cycles += body + extra * period;
    }
    return attempt.finish(true);
}

}  // namespace dream::native::system
