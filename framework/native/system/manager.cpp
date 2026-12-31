#include "native/system/manager.h"

#include "dream/runtime/mem/dc_memory.h"

#include "native/sdk.h"
#include "native/timing.h"

namespace dream::native::system {
namespace {

constexpr unsigned kSlots = 16;
constexpr unsigned kGroup = kSlots * 8;
constexpr timing::Path kYield{9, 1, 13};

bool disjoint_ram(Memory& m, std::uint32_t a, unsigned size_a, std::uint32_t b, unsigned size_b) {
    if (((a | b) & 3u) || !m.stable_poll_address(a, size_a) || !m.stable_poll_address(b, size_b) ||
        !m.fast_writes_enabled())
        return false;
#ifdef DREAM_DEV_INTERPRETER
    if (m.observer)
        return false;
#endif
    const auto* dc = dynamic_cast<const mem::DcMemory*>(&m);
    a &= mem::DcMemory::kRamSize - 1;
    b &= mem::DcMemory::kRamSize - 1;
    return dc && !dc->tracing_writes() && (a + size_a <= b || b + size_b <= a);
}

}  // namespace

ScanStep try_scan_slots(sh4::Ctx& c, Memory& m, std::uint32_t table_base, ScanKind kind) noexcept {
    const sdk::Attempt attempt(sdk::Module::Manager);
    const auto sp = c.r[15];
    const bool indexed = kind == ScanKind::Task02;
    const unsigned test = indexed ? 17 : 11;
    if (!sdk::enabled(sdk::Module::Manager) || c.cycles >= c.next_event ||
        c.next_event - c.cycles <= test + 1 ||
        (!indexed && kind != ScanKind::Task3 && kind != ScanKind::Task4) ||
        !disjoint_ram(m, sp, indexed ? 20 : 16, table_base, 5 * kGroup))
        return ScanStep::Fallback;

    // Read these anew each time. A preceding callback may change the table,
    // the group and even the loop index in the translated caller's stack.
    const auto group = indexed ? m.read32(sp + 12) : (kind == ScanKind::Task3 ? 3u : 4u);
    const auto first = m.read32(sp + 4);
    if ((indexed && group > 2) || first >= kSlots)
        return ScanStep::Fallback;
    const auto base = table_base + group * kGroup;
    const auto budget = c.next_event - c.cycles;
    unsigned cycles = 0;
    auto i = first;
    std::uint32_t fn = 0;
    for (; i < kSlots; ++i) {
        // Address/test and BF taken to a callback are the shortest path.
        if (cycles + test + 1 >= budget)
            break;
        fn = m.read32(base + 8 * i);
        if (fn) {
            cycles += test + 1;
            break;
        }
        // Empty: address/test, BRA, increment, CMP, taken back edge. Only
        // the last slot exits without the taken charge. Leave the entire
        // iteration containing the deadline to AOT, including its IRQ poll.
        const auto next = cycles + test + 2 + 4 + 4 + (i + 1 < kSlots);
        if (next >= budget)
            break;
        cycles = next;
    }
    if (!cycles)
        return ScanStep::Fallback;

    const auto slot = base + 8 * (fn ? i : i - 1);
    m.write32(sp + 8, slot);
    if (i != first)
        m.write32(sp + 4, i);
    c.cycles += cycles;
    if (!fn) {
        // Identical to the guest's CMP/GE and BF. R1/R2 contain the next
        // index, while the stored pointer still refers to the previous slot.
        c.r[1] = c.r[2] = i;
        c.r[3] = kSlots;
        c.t = i == kSlots;
        attempt.finish(true);
        return c.t ? ScanStep::Done : ScanStep::Prefix;
    }
    c.t = 0;
    c.r[1] = indexed ? group * kGroup : slot;
    c.r[2] = fn;
    c.r[3] = indexed ? slot : base;
    attempt.finish(true);
    return ScanStep::Callback;
}

bool try_prepare_yield(sh4::Ctx& c, Memory& m, std::uint32_t current_task, std::uint32_t stamps,
                       std::uint32_t timer_pc) noexcept {
    const sdk::Attempt attempt(sdk::Module::Manager);
    const auto task = c.r[4];
    const auto sp = c.r[15] - 12;
    // Task zero can arm a timer. Leave its separate call and resume path intact.
    if (!sdk::enabled(sdk::Module::Manager) || !task || task > 4 || !kYield.fits(c) ||
        !disjoint_ram(m, sp, 12, current_task, 4))
        return false;

    m.write32(sp + 8, c.r[8]);
    m.write32(sp + 4, c.pr);
    m.write32(sp, task);
    m.write32(current_task, task);
    c.r[15] = sp;
    c.r[1] = timer_pc;
    c.r[2] = current_task;
    c.r[3] = task * 4;
    c.r[8] = stamps + c.r[3];
    c.t = 0;
    c.cycles += kYield.total();
    return attempt.finish(true);
}

}  // namespace dream::native::system
