// Harness implementation of the emitted-code ABI: a function table, direct calls, and hard
// failures for anything that needs the real runtime (exceptions, interrupts, untranslated code).
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/deferred_rte.h"
#include "dream/runtime/sh4/dispatch.h"
#include "dream/runtime/sh4/dispatch_return.h"
#include "dream/runtime/sh4/dispatch_slice.h"
#include "dream/runtime/sh4/translation_plan.h"
#include "dream/runtime/system.h"
#ifdef DREAM_DEV_INTERPRETER
#include "dream/runtime/devinterp/replay.h"
#endif
#include <exception>

#include "dream/runtime/sh4/ops.h"

namespace dream::sh4 {
namespace {

unsigned translation_pins = 0;

// Resolve overlays through the normal table first. A guest PC alone cannot
// identify the implementation, and existing AOT tables have a fixed layout.
struct DispatchTable {
    std::unordered_map<GuestFn, DispatchEntry> calls;
    std::vector<DispatchFn> resumes;

    // Registration can reorder the translation table. Build a parallel
    // index here so ordinary resumes never need to hash a function pointer.
    void reindex(const std::vector<FunctionEntry>& entries) {
        resumes.clear();
        resumes.reserve(entries.size());
        for (const auto& e : entries) {
            const auto it = calls.find(e.fn);
            resumes.push_back(
                it != calls.end() && it->second.resume == e.resume ? it->second.dispatch : nullptr);
        }
    }
};
DispatchTable* dispatch_table = nullptr;

std::vector<FunctionEntry>& table() {
    static std::vector<FunctionEntry> t;
    return t;
}

std::map<std::uint32_t, std::uint32_t>& resume_routes() {
    static std::map<std::uint32_t, std::uint32_t> routes;
    return routes;
}

std::string hex(std::uint32_t v) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%08x", v);
    return buf;
}

}  // namespace

// Direct-mapped cache in front of find_function / call_indirect (declared in abi.h so emitted
// code can hit the cache inline without a cross-TU call).
FnCacheEntry g_fn_cache[kFnCacheSize]{};

namespace {
inline std::size_t fn_cache_slot(std::uint32_t phys) noexcept {
    return (phys >> 1) & (kFnCacheSize - 1);  // guest instructions are two-byte aligned
}

// Resume routes distinguish virtual aliases. Publish the full PC and one-based
// table index together so concurrent lookups cannot see a torn cache entry.
// Registration still requires a quiescent table, as for indirect calls.
constexpr std::size_t kResumeCacheSize = 256;
std::atomic<std::uint64_t> resume_cache[kResumeCacheSize]{};

void flush_resume_cache() noexcept {
    for (auto& slot : resume_cache) slot.store(0, std::memory_order_relaxed);
}

// Anything that can change what find_function would answer has to empty this, or a run would keep
// using a translation that is no longer the right one.
void flush_fn_cache() noexcept {
    flush_resume_cache();
    for (auto& e : g_fn_cache) {
        e.phys = 0;
        e.fn = nullptr;
    }
}
}  // namespace

void register_functions(const FunctionEntry* entries, std::size_t count) noexcept {
    if (translation_pins && count && std::any_of(entries, entries + count, is_translation))
        return;
    flush_fn_cache();
    // Keyed by physical address so every RAM alias (P0/P1/P2/P3) of an entry resolves in O(log n).
    auto& t = table();
    for (std::size_t i = 0; i < count; ++i)
        t.push_back(FunctionEntry{entries[i].address & 0x1FFFFFFFu, entries[i].fn,
                                  entries[i].signature, entries[i].signature_words,
                                  entries[i].end ? entries[i].end & 0x1FFFFFFFu : 0u,
                                  entries[i].resume});
    // Signed (overlay) entries sort before the unconditional one at the same address.
    std::sort(t.begin(), t.end(), [](const FunctionEntry& a, const FunctionEntry& b) {
        if (a.address != b.address)
            return a.address < b.address;
        return (a.signature != nullptr) > (b.signature != nullptr);
    });
    if (dispatch_table)
        dispatch_table->reindex(t);
}

void register_resume_routes(const ResumeRoute* routes, std::size_t count) {
    if (translation_pins)
        return;
    flush_resume_cache();
    auto& index = resume_routes();
    for (std::size_t i = 0; i < count; ++i) {
        const auto [pc, owner] = routes[i];
        auto [it, inserted] = index.emplace(pc, owner);
        if (!inserted && it->second != owner)
            it->second = pc;  // conflicting registrations must not depend on link order
    }
}

namespace {
std::uint32_t g_interp_lo = 0, g_interp_hi = 0;
// Individually hidden functions, in addition to the range. A contiguous range can say "somewhere
// between here and there", which is enough to find a neighbourhood and no more; isolating a bug to
// the function that holds it needs to hide an arbitrary subset, so that a set can be shrunk until
// removing any one member brings the fault back.
std::vector<std::pair<std::uint32_t, std::uint32_t>> g_interp_set;

bool interpreted(std::uint32_t phys) noexcept {
    if (g_interp_lo != g_interp_hi && phys >= g_interp_lo && phys < g_interp_hi)
        return true;
    // Each entry is a whole function, not just its first address: a range hides everything inside
    // a function, including the resume points a non-local return lands on, and a set has to mean
    // the same thing or the two do not answer the same question.
    auto it =
        std::upper_bound(g_interp_set.begin(), g_interp_set.end(), phys,
                         [](std::uint32_t a, const std::pair<std::uint32_t, std::uint32_t>& e) {
                             return a < e.first;
                         });
    if (it == g_interp_set.begin())
        return false;
    --it;
    return phys < it->second;
}
}  // namespace

ReplayScope::ReplayScope(std::uint32_t fn_address, std::uint32_t assumed_mode) noexcept
    : fn_(fn_address), assumed_(assumed_mode), uncaught_(std::uncaught_exceptions()) {
#ifdef DREAM_DEV_INTERPRETER
    if (auto* r = ::dream::devinterp::replay())
        r->enter(fn_, assumed_);
#endif
}

ReplayScope::~ReplayScope() {
#ifdef DREAM_DEV_INTERPRETER
    // A non-local return unwinds through here. Running the interpreter while an exception is in
    // flight would be a second control transfer on top of the first, so the call is abandoned.
    if (auto* r = ::dream::devinterp::replay())
        r->exit(fn_, std::uncaught_exceptions() != uncaught_);
#endif
}

TranslationPlan translation_plan() noexcept {
    return {table(), resume_routes(), g_interp_lo, g_interp_hi, g_interp_set};
}

TranslationPin::TranslationPin() noexcept {
    ++translation_pins;
}
TranslationPin::~TranslationPin() {
    --translation_pins;
}

void set_interpret_range(std::uint32_t lo, std::uint32_t hi) noexcept {
    if (translation_pins)
        return;
    g_interp_lo = lo & 0x1FFFFFFFu;
    g_interp_hi = hi & 0x1FFFFFFFu;
    flush_fn_cache();  // hiding a function changes what find_function answers for it
}

void set_interpret_functions(const std::vector<std::pair<std::uint32_t, std::uint32_t>>& fns) {
    if (translation_pins)
        return;
    g_interp_set.clear();
    g_interp_set.reserve(fns.size());
    for (const auto& [lo, hi] : fns)
        if (hi > lo)
            g_interp_set.push_back({lo & 0x1FFFFFFFu, hi & 0x1FFFFFFFu});
    std::sort(g_interp_set.begin(), g_interp_set.end());
    flush_fn_cache();  // same reason as the range above
}

GuestFn find_function(std::uint32_t address, ::dream::Memory* m) noexcept {
    const std::uint32_t phys = address & 0x1FFFFFFFu;
    FnCacheEntry& slot = g_fn_cache[fn_cache_slot(phys)];
    if (slot.fn != nullptr && slot.phys == phys)
        return slot.fn;
    const auto& t = table();
    if (interpreted(phys))
        return nullptr;
    auto it =
        std::lower_bound(t.begin(), t.end(), phys,
                         [](const FunctionEntry& e, std::uint32_t a) { return e.address < a; });
    for (; it != t.end() && it->address == phys; ++it) {
        if (!it->signature) {
            // Reached only when no signed entry precedes it at this address, so this answer cannot
            // change while the table and the interpret set stand.
            slot.phys = phys;
            slot.fn = it->fn;
            return it->fn;
        }
        if (!m)
            continue;
        bool same = true;
        for (std::uint32_t i = 0; same && i < it->signature_words; ++i)
            same = m->code16(address + 2 * i) == it->signature[i];
        if (same)
            return it->fn;
    }
    return nullptr;
}

namespace {
Hooks* g_hooks = nullptr;
System* g_system = nullptr;
}  // namespace

void set_hooks(Hooks* h) noexcept {
    g_hooks = h;
    g_system = dynamic_cast<System*>(h);
}
Hooks* hooks() noexcept {
    return g_hooks;
}

namespace {
// The registered function whose range contains `address` and whose signature (if any) matches
// memory. Ranges can overlap (discovery keeps shared tails as their own functions), so the scan
// walks back from the first entry above the address.
const FunctionEntry* find_containing(std::uint32_t address, ::dream::Memory& m,
                                     bool& stable) noexcept {
    const auto& t = table();
    const std::uint32_t phys = address & 0x1FFFFFFFu;
    auto it =
        std::upper_bound(t.begin(), t.end(), phys,
                         [](std::uint32_t a, const FunctionEntry& e) { return a < e.address; });
    for (int n = 0; it != t.begin() && n < 1024; ++n) {
        --it;
        if (!it->end || phys < it->address || phys >= it->end)
            continue;
        if (!it->signature)
            return &*it;
        // Even a failed overlay check makes the eventual fallback depend on RAM.
        stable = false;
        bool same = true;
        for (std::uint32_t i = 0; same && i < it->signature_words; ++i)
            same = m.code16(it->address + 2 * i) == it->signature[i];
        if (same)
            return &*it;
    }
    return nullptr;
}

// Use the same address space as the emitted switch. Never redirect an exact
// entry, a signature-selected overlay or a function hidden for interpretation.
const FunctionEntry* resolve_resume(std::uint32_t pc, ::dream::Memory& m, bool& stable) noexcept {
    const auto* entry = find_containing(pc, m, stable);
    if (entry && (entry->signature || entry->address == (pc & 0x1FFFFFFFu)))
        return entry;
    const auto& index = resume_routes();
    const auto it = index.find(pc);
    if (it == index.end() || it->second == pc)
        return entry;
    const auto owner = it->second & 0x1FFFFFFFu;
    if (!interpreted(owner)) {
        const auto* target = find_containing(it->second, m, stable);
        if (target && target->address == owner && !target->signature && target->resume)
            return target;
    }
    return entry;
}

const FunctionEntry* find_resume(std::uint32_t pc, ::dream::Memory& m) noexcept {
    auto& slot = resume_cache[(pc >> 1) & (kResumeCacheSize - 1)];
    const auto cached = slot.load(std::memory_order_relaxed);
    const auto index = static_cast<std::uint32_t>(cached);
    if (index && (cached >> 32) == pc)
        return &table()[index - 1];

    bool stable = true;
    const auto* entry = resolve_resume(pc, m, stable);
    if (entry && stable) {
        const auto ordinal = static_cast<std::uint64_t>(entry - table().data()) + 1;
        if (ordinal <= UINT32_MAX)
            slot.store((std::uint64_t{pc} << 32) | ordinal, std::memory_order_relaxed);
    }
    return entry;
}
}  // namespace

#ifdef DREAM_RUNTIME_INTERPRETER
namespace {
auto& timing_cuts() {
    static std::unordered_multimap<std::uint32_t, GuestFn> cuts;
    return cuts;
}
}  // namespace

void register_timing_cuts(const TimingCut* cuts, std::size_t count) {
    if (translation_pins)
        return;
    auto& index = timing_cuts();
    for (std::size_t i = 0; i < count; ++i) index.emplace(cuts[i].pc & 0x1FFFFFFFu, cuts[i].owner);
}

bool timing_cut_after(std::uint32_t pc, ::dream::Memory& m, GuestFn owner) {
    const auto& cuts = timing_cuts();
    const auto [first, last] = cuts.equal_range(pc & 0x1FFFFFFFu);
    if (first == last)
        return false;
    if (!owner) {
        // Use the containing translation even if it was hidden for replay.
        bool stable = true;
        const auto* entry = find_containing(pc, m, stable);
        if (!entry)
            return false;
        owner = entry->fn;
    }
    return std::any_of(first, last, [owner](const auto& cut) { return cut.second == owner; });
}
#endif

namespace {
bool trace_nonlocal() {
    static const bool on = std::getenv("DREAM_TRACE_NONLOCAL") != nullptr;
    return on;
}
}  // namespace

void nonlocal_return(Ctx& c, ::dream::Memory&, std::uint32_t pc) {
    if (trace_nonlocal())
        std::fprintf(stderr, "nonlocal: rts from pc 0x%08x to 0x%08x (r15 0x%08x)\n", c.pc, pc,
                     c.r[15]);
    c.pc = pc;
    throw NonLocalReturn{pc};
}

void resume_miss(Ctx& c, ::dream::Memory& m, std::uint32_t pc) {
    if (g_hooks) {
        g_hooks->on_resume(c, m, pc);
        return;
    }
    throw std::runtime_error("cannot resume translated code at " + hex(pc));
}

void register_dispatch_entries(const DispatchEntry* entries, std::size_t count) {
    if (translation_pins || !count)
        return;
    static DispatchTable index;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& e = entries[i];
        if (e.fn && e.resume && e.dispatch)
            index.calls.insert_or_assign(e.fn, e);
    }
    index.reindex(table());
    dispatch_table = &index;
}

namespace {
bool dispatch_enabled() {
    if (!dispatch_table || g_interp_lo != g_interp_hi || !g_interp_set.empty() || trace_nonlocal())
        return false;
#ifdef DREAM_DEV_INTERPRETER
    if (devinterp::replay())
        return false;
#endif
    return true;
}

bool resume_impl(Ctx& c, ::dream::Memory& m, std::uint32_t pc, bool handoff) {
    // DREAM_TRACE_GUEST=addr[:addr...]: name every entry into one of the listed guest addresses
    // with its registers, from the translated path as well as the interpreter. A title that
    // restores a bad task context is otherwise just a jump into 0xFFFFFFFF.
    {
        static const char* spec = std::getenv("DREAM_TRACE_GUEST");
        if (spec && *spec) {
            static thread_local bool init = false;
            static std::vector<std::uint32_t> what;
            if (!init) {
                init = true;
                const char* p = spec;
                while (*p) {
                    char* end = nullptr;
                    const unsigned long v = std::strtoul(p, &end, 0);
                    if (end == p)
                        break;
                    what.push_back(static_cast<std::uint32_t>(v));
                    p = *end == ':' ? end + 1 : end;
                }
            }
            for (std::uint32_t a : what) {
                if (pc == a) {
                    std::fprintf(stderr,
                                 "guest enter %08x r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x "
                                 "r15=%08x pr=%08x gbr=%08x [gbr]=%08x [+4]=%08x [+14]=%08x\n",
                                 pc, c.r[0], c.r[1], c.r[2], c.r[3], c.r[4], c.r[15], c.pr, c.gbr,
                                 m.read32(c.gbr), m.read32(c.gbr + 4), m.read32(c.gbr + 0x14));
                    break;
                }
            }
        }
    }
    if (trace_nonlocal()) {
        const FunctionEntry* e = find_resume(pc, m);
        std::fprintf(stderr, "resume: 0x%08x -> %s 0x%08x (pr 0x%08x r15 0x%08x)\n", pc,
                     e ? (e->address == (pc & 0x1FFFFFFFu) ? "entry" : "inside") : "untranslated",
                     e ? e->address : 0u, c.pr, c.r[15]);
    }
    c.pc = pc;
    const std::uint32_t phys = pc & 0x1FFFFFFFu;
    if (!interpreted(phys)) {
        if (const FunctionEntry* e = find_resume(pc, m)) {
            if (handoff && dispatch_table) {
                const auto alt = dispatch_table->resumes[e - table().data()];
                if (alt && dispatch_enabled())
                    return alt(c, m, e->address == phys ? 0 : pc);
            }
            if (e->address == phys) {
                e->fn(c, m);
                return false;
            }
            if (e->resume) {
                e->resume(c, m, pc);
                return false;
            }
        }
    }
    resume_miss(c, m, pc);
    return false;
}
}  // namespace

void resume_at(Ctx& c, ::dream::Memory& m, std::uint32_t pc) {
    resume_impl(c, m, pc, false);
}

bool dispatch_call(Ctx& c, Memory& m, GuestFn fn) {
    if (dispatch_enabled()) {
        const auto it = dispatch_table->calls.find(fn);
        if (it != dispatch_table->calls.end())
            return it->second.dispatch(c, m, 0);
    }
    fn(c, m);
    return false;
}

bool dispatch_call(Ctx& c, Memory& m, std::uint32_t target) {
    if (GuestFn fn = find_function(target, &m))
        return dispatch_call(c, m, fn);
    call_indirect_slow(c, m, target);
    return false;
}

bool dispatch_poll(Ctx& c, Memory& m) {
    if (g_system && &g_system->ctx == &c && &g_system->memory == &m && dispatch_enabled())
        return g_system->poll_dispatch(c, m);
    deliver_irq(c, m);
    return false;
}

bool dispatch_rte(Ctx& c, Memory& m) {
    // Task yields outside an exception still need the idle history and the
    // guarded scheduler's scope. Custom hooks keep their original semantics.
    static const bool trace = std::getenv("DREAM_TRACE_SWITCH") != nullptr;
    if (g_system && &g_system->ctx == &c && &g_system->memory == &m &&
        g_system->in_exception_frame() && !trace && dispatch_enabled())
        return g_system->rte_dispatch(c, m);
    return !rte(c, m);
}

namespace {
bool g_idle_skip = false;
struct IdleHistory {
    std::uint32_t spc = 0, sp = 0;
    unsigned repeat = 0;
};

struct DeferredRteScope;
// MinGW i686 resolves each TLS variable through pthread_getspecific. Borrow
// this thread's state for one dispatcher invocation, including its resume loop.
// Keep the registration live so a callback can change it for the next resume.
struct DispatchState {
    DeferredRte rte;
    DeferredIdle idle = nullptr;
    DeferredRteScope* scope = nullptr;
    IdleHistory history;
#ifdef DREAM_NETPLAY
    Ctx* owner = nullptr;
#endif
};
thread_local DispatchState g_dispatch;

struct DeferredRteScope {
    DeferredRteScope(DispatchState& state, Ctx& c) noexcept
        : dispatch(state),
          ctx(c),
          entry_sp(c.r[15]),
          entry_gbr(c.gbr),
          config(state.rte),
          prior(std::exchange(state.scope, this)) {}
    ~DeferredRteScope() { dispatch.scope = prior; }

    DispatchState& dispatch;
    Ctx& ctx;
    std::uint32_t entry_sp;
    std::uint32_t entry_gbr;
    DeferredRte config;
    DeferredRteScope* prior;
    bool pending = false;
};

bool resume_with_rte_scope(DispatchState& state, Ctx& c, ::dream::Memory& m, std::uint32_t pc,
                           std::uint32_t stop_pr, bool dispatch_observed) {
    bool eligible = state.rte.guard && pc == state.rte.entry_pc && g_interp_lo == g_interp_hi &&
                    g_interp_set.empty() && !trace_nonlocal();
#ifdef DREAM_DEV_INTERPRETER
    eligible = eligible && !devinterp::replay();
#endif
    if (eligible) {
        DeferredRteScope scope(state, c);
        if (state.idle && !g_idle_skip) {
            // Do not replace an overlay, a miss or a disabled continuation.
            const auto* e = find_resume(pc, m);
            if (e && !e->signature && (e->resume || e->address == (pc & 0x1fffffffu)) &&
                state.idle(scope.config.patch, c, m, stop_pr, dispatch_observed))
                return true;
        }
        resume_at(c, m, pc);
        return scope.pending;
    }
    return resume_impl(c, m, pc, dispatch_observed);
}

#ifdef DREAM_NETPLAY
// Only the outer loop with a dispatch hook can suspend its guest.
struct DispatchScope {
    DispatchScope(DispatchState& state, Ctx* owner) noexcept
        : dispatch(state), prior(std::exchange(state.owner, owner)) {}
    ~DispatchScope() { dispatch.owner = prior; }
    DispatchState& dispatch;
    Ctx* prior;
};
#endif

template <typename Start>
void run_guest_impl(Ctx& c, ::dream::Memory& m, Start start, const DispatchHook* hook = nullptr,
                    DispatchSlice* slice = nullptr) {
    auto& state = g_dispatch;
#ifdef DREAM_NETPLAY
    DispatchScope dispatch(state, hook || slice ? &c : nullptr);
#endif
    bool resumed = slice && std::exchange(slice->paused, false);
    const std::uint32_t stop_pr = resumed ? slice->stop_pr : c.pr;
    std::uint32_t pc = resumed ? slice->pc : 0;
    bool at_boundary = resumed;
    for (;;) {
        try {
            if (!resumed) {
                start();
                return;  // the entry function returned through PR, as translated code does
            }
            // After a non-local return the host stack no longer mirrors the guest's: every return
            // comes back here and continues at PR.
            if (hook)
                (*hook)(pc);
            if (slice && !at_boundary && slice->ready()) {
                slice->stop_pr = stop_pr;
                slice->pc = pc;
                slice->paused = true;
                return;
            }
            at_boundary = false;
            if (resume_with_rte_scope(state, c, m, pc, stop_pr, hook || slice)) {
                pc = c.pc;
                if (pc == stop_pr)
                    return;
                continue;
            }
            if (c.pr == stop_pr)
                return;
            if (trace_nonlocal())
                std::fprintf(
                    stderr,
                    "run_guest: resumed code returned (pc 0x%08x), continuing at pr 0x%08x\n", c.pc,
                    c.pr);
            pc = c.pr;
        } catch (const NonLocalReturn& n) {
            if (n.pc == stop_pr)
                return;
            pc = n.pc;
            resumed = true;
        }
    }
}
}  // namespace

void set_deferred_rte(DeferredRte config) noexcept {
    set_deferred_rte_with_idle(config, nullptr);
}

void set_deferred_rte_with_idle(DeferredRte config, DeferredIdle idle) noexcept {
    g_dispatch.rte = config;
    g_dispatch.idle = idle;
}

void clear_deferred_rte(void* owner) noexcept {
    if (g_dispatch.rte.patch == owner)
        set_deferred_rte({});
}

bool deferred_rte_same_gbr(const Ctx& c) noexcept {
    const auto* scope = g_dispatch.scope;
    return scope && &scope->ctx == &c && scope->entry_gbr == c.gbr;
}

bool deferred_rte_pending(const Ctx& c) noexcept {
    const auto* scope = g_dispatch.scope;
    return scope && &scope->ctx == &c && scope->pending;
}

void run_guest(Ctx& c, ::dream::Memory& m, std::uint32_t entry) {
    run_guest_impl(c, m, [&] { call_indirect(c, m, entry); });
}

void run_guest(Ctx& c, ::dream::Memory& m, GuestFn entry) {
    run_guest_impl(c, m, [&] { entry(c, m); });
}

void run_with_dispatch(Ctx& c, Memory& memory, std::uint32_t entry, const DispatchHook& hook) {
    run_guest_impl(c, memory, [&] { call_indirect(c, memory, entry); }, hook ? &hook : nullptr);
}

void run_slice(Ctx& c, Memory& memory, std::uint32_t entry, DispatchSlice& slice) {
    run_guest_impl(c, memory, [&] { call_indirect(c, memory, entry); }, nullptr, &slice);
}

#ifdef DREAM_NETPLAY
bool owns_dispatch_loop(const Ctx& c) noexcept {
    return g_dispatch.owner == &c;
}
#endif

void capture_dispatch(Checkpoint& slot) {
    // The owner of the guard rebinds it to this boot's patch object.
    slot.keep(g_dispatch.history);
    slot.on_restore([] { set_deferred_rte({}); });
    slot.on_restore(flush_fn_cache);
}

void call_indirect_slow(Ctx& c, ::dream::Memory& m, std::uint32_t target) {
    if (GuestFn fn = find_function(target, &m)) {
        fn(c, m);
        return;
    }
    // A call or jump through a register that lands *inside* an already-translated function. That
    // is an ordinary thing for SH-4 code to do and it is not a missing translation: the block is
    // compiled, it simply is not a function entry and so has no row of its own in the table. The
    // function's resume entry can start at any of its block starts, which is the same door a
    // non-local return comes through.
    //
    // Without this, the only way to reach such a block was to name it in the game's TOML as an
    // extra discovery seed -- which gives it top rank, makes the enclosing function's branch to it
    // "foreign" (translator/src/analysis/discover.cpp), and truncates that function. Crazy Taxi's
    // display-list builder was split that way and produced corrupt texture control words: 152
    // texture decode failures against none. Reaching the block is the runtime's job, not the
    // config's.
    const std::uint32_t phys = target & 0x1FFFFFFFu;
    if (!interpreted(phys)) {
        if (const FunctionEntry* e = find_resume(target, m); e && e->resume) {
            c.pc = target;
            // resume() dispatches on its own block starts and calls resume_miss for anything else,
            // so a target that is inside the range but not a block start still faults honestly
            // rather than running from the wrong place.
            e->resume(c, m, target);
            return;
        }
    }
    if (g_hooks) {
        g_hooks->on_untranslated(c, m, target);
        return;
    }
    throw std::runtime_error("untranslated call target " + hex(target) + " from pc " + hex(c.pc));
}

void deliver_irq(Ctx& c, ::dream::Memory& m) {
#ifdef DREAM_DEV_INTERPRETER
    if (auto* r = devinterp::replay())
        r->interrupt(c);
#endif
    if (g_hooks) {
        g_hooks->on_poll(c, m);
        return;
    }
    c.next_event = ~std::uint64_t{0};  // the bare harness never raises interrupts
}

void trapa(Ctx& c, ::dream::Memory& m, std::uint32_t imm) {
#ifdef DREAM_DEV_INTERPRETER
    if (auto* r = devinterp::replay())
        r->interrupt(c);
#endif
    if (g_hooks) {
        g_hooks->on_trapa(c, m, imm);
        return;
    }
    throw std::runtime_error("TRAPA #" + std::to_string(imm) + " at " + hex(c.pc) +
                             " (no exception model in the bare harness)");
}

void set_idle_skip(bool enabled) noexcept {
    g_idle_skip = enabled;
}

bool rte(Ctx& c, ::dream::Memory& m) {
#ifdef DREAM_DEV_INTERPRETER
    if (auto* r = devinterp::replay())
        r->interrupt(c);
#endif
    if (g_hooks) {
        static const bool trace = std::getenv("DREAM_TRACE_SWITCH") != nullptr;
        if (trace && (c.spc >> 24) >= 0x8Fu) {
            std::fprintf(stderr, "rte to bad spc=%08x pc=%08x ssr=%08x gbr=%08x pr=%08x\n", c.spc,
                         c.pc, c.ssr, c.gbr, c.pr);
            std::fprintf(stderr, "  regs:");
            for (int i = 0; i < 16; ++i) std::fprintf(stderr, " r%d=%08x", i, c.r[i]);
            std::fprintf(stderr, "\n");
        }
        const bool unwind = g_hooks->in_exception_frame();
        // Cooperative yield-to-self idle-skip: when a thread repeatedly executes RTE back to the
        // exact same (spc, sp) without another runnable thread, advance cycles straight to
        // the next scheduled hardware event instead of burning millions of host cycles spinning.
        auto& state = g_dispatch;
        if (g_idle_skip && !unwind) {
            auto& history = state.history;
            if (c.spc == history.spc && c.r[15] == history.sp) {
                if (++history.repeat >= 4 && c.cycles < c.next_event)
                    c.cycles = c.next_event;
            } else {
                history = {c.spc, c.r[15], 0};
            }
        }
        auto* scope = state.scope;
        const bool defer = !unwind && scope && &scope->ctx == &c &&
                           scope->config.guard(scope->config.patch, c, m, scope->entry_sp);
        g_hooks->on_rte(c, m);
        if (defer) {
            // The guarded calls return to run_guest, which re-enters at SPC and polls normally.
            scope->pending = true;
            return true;
        }
        return unwind;
    }
    // The bare harness delivers no exceptions, so an RTE can only be a jump.
    write_sr(c, c.ssr);
    c.pc = c.spc;
    return false;
}

void unimplemented(Ctx& c, std::uint32_t raw, std::uint32_t pc) {
    char buf[96];
    std::snprintf(buf, sizeof buf, "unimplemented instruction 0x%04x at 0x%08x", raw, pc);
    c.pc = pc;
    throw std::runtime_error(buf);
}

// DREAM_TRACE_RETURNS=path: one line per guest return with the rts address and the register
// state, from translated code built with --trace and from the dev interpreter alike, so the two
// runs of a title can be diffed to the first divergent return (docs/runtime-devinterp.md).
void trace_return(Ctx& c, ::dream::Memory&, std::uint32_t rts_pc) {
    static FILE* out = [] {
        const char* path = std::getenv("DREAM_TRACE_RETURNS");
        return path ? std::fopen(path, "w") : nullptr;
    }();
    if (!out)
        return;
    std::fprintf(out, "%08x", rts_pc);
    for (int i = 0; i < 16; ++i) std::fprintf(out, " %08x", c.r[i]);
    std::fprintf(out, " %08x %08x\n", c.pr, read_sr(c));
}

}  // namespace dream::sh4
