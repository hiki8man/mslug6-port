// Harness implementation of the emitted-code ABI: a function table, direct calls, and hard
// failures for anything that needs the real runtime (exceptions, interrupts, untranslated code).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/sh4/deferred_rte.h"
#include "dream/runtime/sh4/dispatch.h"
#ifdef DREAM_DEV_INTERPRETER
#include "dream/runtime/devinterp/replay.h"
#endif
#include <exception>

#include "dream/runtime/sh4/ops.h"

namespace dream::sh4 {
namespace {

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

// Anything that can change what find_function would answer has to empty this, or a run would keep
// using a translation that is no longer the right one.
void flush_fn_cache() noexcept {
    for (auto& e : g_fn_cache) {
        e.phys = 0;
        e.fn = nullptr;
    }
}
}  // namespace

void register_functions(const FunctionEntry* entries, std::size_t count) noexcept {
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
}

void register_resume_routes(const ResumeRoute* routes, std::size_t count) {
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
    if (std::uncaught_exceptions() != uncaught_)
        return;
    if (auto* r = ::dream::devinterp::replay())
        r->exit(fn_);
#endif
}

void set_interpret_range(std::uint32_t lo, std::uint32_t hi) noexcept {
    g_interp_lo = lo & 0x1FFFFFFFu;
    g_interp_hi = hi & 0x1FFFFFFFu;
    flush_fn_cache();  // hiding a function changes what find_function answers for it
}

void set_interpret_functions(const std::vector<std::pair<std::uint32_t, std::uint32_t>>& fns) {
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
            same = m->read16(address + 2 * i) == it->signature[i];
        if (same)
            return it->fn;
    }
    return nullptr;
}

namespace {
Hooks* g_hooks = nullptr;
}

void set_hooks(Hooks* h) noexcept {
    g_hooks = h;
}
Hooks* hooks() noexcept {
    return g_hooks;
}

namespace {
// The registered function whose range contains `address` and whose signature (if any) matches
// memory. Ranges can overlap (discovery keeps shared tails as their own functions), so the scan
// walks back from the first entry above the address.
const FunctionEntry* find_containing(std::uint32_t address, ::dream::Memory* m) noexcept {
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
        if (!m)
            continue;
        bool same = true;
        for (std::uint32_t i = 0; same && i < it->signature_words; ++i)
            same = m->read16(it->address + 2 * i) == it->signature[i];
        if (same)
            return &*it;
    }
    return nullptr;
}

// Use the same address space as the emitted switch. Never redirect an exact
// entry, a signature-selected overlay or a function hidden for interpretation.
const FunctionEntry* find_resume(std::uint32_t pc, ::dream::Memory& m) noexcept {
    const auto* entry = find_containing(pc, &m);
    if (entry && (entry->signature || entry->address == (pc & 0x1FFFFFFFu)))
        return entry;
    const auto& index = resume_routes();
    const auto it = index.find(pc);
    if (it == index.end() || it->second == pc)
        return entry;
    const auto owner = it->second & 0x1FFFFFFFu;
    if (!interpreted(owner)) {
        const auto* target = find_containing(it->second, &m);
        if (target && target->address == owner && !target->signature && target->resume)
            return target;
    }
    return entry;
}
}  // namespace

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

void resume_at(Ctx& c, ::dream::Memory& m, std::uint32_t pc) {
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
            if (e->address == phys) {
                e->fn(c, m);
                return;
            }
            if (e->resume) {
                e->resume(c, m, pc);
                return;
            }
        }
    }
    resume_miss(c, m, pc);
}

namespace {
thread_local DeferredRte g_deferred_rte;
struct IdleHistory {
    std::uint32_t spc = 0, sp = 0;
    unsigned repeat = 0;
};
thread_local IdleHistory g_idle;

struct DeferredRteScope;
thread_local DeferredRteScope* g_deferred_rte_scope = nullptr;

struct DeferredRteScope {
    explicit DeferredRteScope(Ctx& c) noexcept
        : ctx(c),
          entry_sp(c.r[15]),
          config(g_deferred_rte),
          prior(std::exchange(g_deferred_rte_scope, this)) {}
    ~DeferredRteScope() { g_deferred_rte_scope = prior; }

    Ctx& ctx;
    std::uint32_t entry_sp;
    DeferredRte config;
    DeferredRteScope* prior;
    bool pending = false;
};

bool resume_with_rte_scope(Ctx& c, ::dream::Memory& m, std::uint32_t pc) {
    bool eligible = g_deferred_rte.guard && pc == g_deferred_rte.entry_pc &&
                    g_interp_lo == g_interp_hi && g_interp_set.empty() && !trace_nonlocal();
#ifdef DREAM_DEV_INTERPRETER
    eligible = eligible && !devinterp::replay();
#endif
    if (eligible) {
        DeferredRteScope scope(c);
        resume_at(c, m, pc);
        return scope.pending;
    }
    resume_at(c, m, pc);
    return false;
}

#ifdef DREAM_NETPLAY
// This is a request to unwind to a particular host dispatch loop. Never let it
// escape to a nested run_guest(), another session, or a stored guest checkpoint.
struct DispatchRequest;
thread_local DispatchRequest* g_dispatch = nullptr;
struct DispatchRequest {
    explicit DispatchRequest(Ctx* ctx) noexcept
        : owner(ctx), prior(std::exchange(g_dispatch, this)) {}
    ~DispatchRequest() { g_dispatch = prior; }

    Ctx* owner;
    DispatchRequest* prior;
    std::uint64_t earliest = 0;
    DispatchGuard guard = nullptr;
};
#endif

template <typename Start>
void run_guest_impl(Ctx& c, ::dream::Memory& m, Start start, const DispatchHook* hook = nullptr) {
#ifdef DREAM_NETPLAY
    DispatchRequest request(hook ? &c : nullptr);
#endif
    const std::uint32_t stop_pr = c.pr;
    std::uint32_t pc = 0;
    bool resumed = false;
    for (;;) {
        try {
            if (!resumed) {
                start();
                return;  // the entry function returned through PR, as translated code does
            }
            // After a non-local return the host stack no longer mirrors the guest's: every return
            // comes back here and continues at PR.
            if (hook) {
#ifdef DREAM_NETPLAY
                request.guard = nullptr;
#endif
                (*hook)(pc);
            }
            if (resume_with_rte_scope(c, m, pc)) {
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
    g_deferred_rte = config;
}

bool deferred_rte_pending(const Ctx& c) noexcept {
    const auto* scope = g_deferred_rte_scope;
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

#ifdef DREAM_NETPLAY
void request_dispatch(Ctx& c, std::uint64_t earliest, DispatchGuard guard) noexcept {
    if (g_dispatch && g_dispatch->owner == &c) {
        g_dispatch->earliest = earliest;
        g_dispatch->guard = guard;
    }
}
#endif

void capture_dispatch(Checkpoint& slot) {
    // The owner of the guard rebinds it to this boot's patch object.
    slot.keep(g_idle);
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
    if (g_hooks) {
#ifdef DREAM_NETPLAY
        const auto pc = c.pc;
#endif
        g_hooks->on_poll(c, m);
#ifdef DREAM_NETPLAY
        // Finish all scheduled device work and pending IRQs before yielding. A
        // context switch during the poll already returned to the dispatcher.
        const auto* request = g_dispatch;
        if (!request || !request->guard || request->owner != &c || c.cycles < request->earliest ||
            c.pc != pc || g_hooks->in_exception_frame() || g_deferred_rte_scope ||
            !request->guard(pc, c.pr))
            return;
        const auto phys = pc & 0x1FFFFFFFu;
        if (interpreted(phys))
            return;
        const auto* entry = find_containing(pc, &m);
        if (entry && entry->resume && entry->address != phys)
            nonlocal_return(c, m, pc);
#endif
        return;
    }
    c.next_event = ~std::uint64_t{0};  // the bare harness never raises interrupts
}

void trapa(Ctx& c, ::dream::Memory& m, std::uint32_t imm) {
    if (g_hooks) {
        g_hooks->on_trapa(c, m, imm);
        return;
    }
    throw std::runtime_error("TRAPA #" + std::to_string(imm) + " at " + hex(c.pc) +
                             " (no exception model in the bare harness)");
}

namespace {
bool g_idle_skip = false;
}

void set_idle_skip(bool enabled) noexcept {
    g_idle_skip = enabled;
}

bool rte(Ctx& c, ::dream::Memory& m) {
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
        // exact same (spc, sp) without another runnable thread (e.g. Nindows2 idle thread #4
        // spinning during NOW LOADING), advance cycles straight to
        // the next scheduled hardware event instead of burning millions of host cycles spinning.
        if (g_idle_skip && !unwind) {
            if (c.spc == g_idle.spc && c.r[15] == g_idle.sp) {
                if (++g_idle.repeat >= 4 && c.cycles < c.next_event)
                    c.cycles = c.next_event;
            } else {
                g_idle = {c.spc, c.r[15], 0};
            }
        }
        auto* scope = g_deferred_rte_scope;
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
