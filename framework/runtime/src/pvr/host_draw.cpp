#include "dream/runtime/pvr/host_draw.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <map>
#include <stdexcept>
#include <utility>

#include "dream/runtime/pvr/core.h"
#include "dream/runtime/pvr/draw_trace.h"

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#define DREAM_LAZY_SQ 1
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace dream::pvr {
namespace {
thread_local HostDraw* listener = nullptr;
constexpr unsigned ram_size = mem::DcMemory::kRamSize;
constexpr unsigned page_size = 4096;
using Count = unsigned long long;

[[maybe_unused]]
void load_vertices(HostStrip& r, const HostStrip::Queues& before, const std::uint8_t* src,
                   unsigned count, unsigned stride, unsigned first, bool paired,
                   HostDraw::Word tail) {
    r.vertices.resize(count);
    for (unsigned i = 0; i < count; ++i, src += stride) {
        auto& v = r.vertices[i];
        const auto& old = before[(first + i) & 1];
        if (stride == 16) {
            std::memcpy(v.data(), src, 12);
            v[3] = old[4];
            v[4] = old[5];
            std::memcpy(&v[5], src + 12, 4);
        } else {
            std::memcpy(v.data(), src, stride);
        }
        if (stride != 28)
            v[6] = paired ? tail : old[7];
    }
}
}  // namespace

bool HostStrip::supported(Word pcw) noexcept {
    const auto list = (pcw >> 24) & 7;
    return pcw >> 29 == 4 && !(pcw & 0x30070u) && (pcw & 9u) != 9u &&
           (list == 0 || list == 2 || list == 4);
}

void HostStrip::packet(unsigned i, Word* words) const noexcept {
    if (continuation)
        ++i;
    if (!i) {
        std::copy(material.begin(), material.end(), words);
        std::copy(header_tail.begin(), header_tail.end(), words + 4);
        return;
    }
    words[0] = complete && i == vertices.size() ? 0xf0000000u : 0xe0000000u;
    const auto& v = vertices[i - 1];
    std::copy(v.begin(), v.end(), words + 1);
}

// A slot is local to the emulation thread. Only lists crossing the render
// boundary need shared ownership. Generation zero denotes an empty slot.
struct RecordId {
    std::uint16_t block = 0;
    std::uint16_t index = 0;
    std::uint32_t generation = 0;
};

struct HostRecord : HostStrip {
    HostRecord(RecordId key, std::pmr::memory_resource* pool) : HostStrip(pool), id(key) {}
    RecordId id;
    bool intact = true;
};

struct HostBlock {
    static constexpr unsigned capacity = 128;
    static constexpr unsigned vertices = capacity * 4;
    alignas(HostStrip::Vertex) std::byte storage[vertices * sizeof(HostStrip::Vertex)];
    std::pmr::monotonic_buffer_resource arena{storage, sizeof storage};
    std::vector<HostRecord> records;
    std::atomic<unsigned> references{1};
    unsigned resident = 0;
    unsigned used = 0;
    std::uint32_t generation = 1;

    HostBlock() { records.reserve(capacity); }  // stable pointers even with live readers
    void recycle() noexcept {
        records.clear();
        arena.release();
        used = 0;
        if (++generation == 0)
            generation = 1;
    }
};

HostList::BlockRef::BlockRef() : ptr(new HostBlock) {}
HostList::BlockRef::BlockRef(const BlockRef& other) noexcept : ptr(other.ptr) {
    if (ptr)
        ptr->references.fetch_add(1, std::memory_order_relaxed);
}
HostList::BlockRef::BlockRef(BlockRef&& other) noexcept : ptr(std::exchange(other.ptr, nullptr)) {}
HostList::BlockRef& HostList::BlockRef::operator=(BlockRef other) noexcept {
    std::swap(ptr, other.ptr);
    return *this;
}
HostList::BlockRef::~BlockRef() {
    if (ptr && ptr->references.fetch_sub(1, std::memory_order_acq_rel) == 1)
        delete ptr;
}

// The AOT may dereference the RAM pointer directly. A store observer alone
// cannot detect that. Protect only pages wholly inside this machine's RAM.
// Each slot identifies a producer, never a copy of a guest parameter.
struct HostDraw::State : Routing {
    struct Page {
        // An allocation need not be 32-byte aligned. A boundary packet may
        // belong to two pages. Restore only the bytes on the faulting page.
        std::array<RecordId, page_size / 32 + 1> slots{};
        std::array<std::uint8_t, page_size> background;
        bool guarded = false;
    };
    std::array<std::unique_ptr<Page>, ram_size / page_size + 1> pages;
    std::vector<HostList::BlockRef> pool;
    unsigned current = 0;
    VertexLayout layout{};
    Word explicit_config = 0;
    Word explicit_descriptor = 0;
    VertexLayoutSpec explicit_spec{};
    Count layouts = 0, rejected = 0, reused = 0;
    Count continuations = 0, prepacked = 0, fifo_runs = 0;
    std::uint8_t* ram;
    std::uintptr_t base;
    unsigned bias;
    void* handler = nullptr;
    HostList active;
    std::map<Word, HostList> saved;
    HostList rendering;
    unsigned restored_strips = 0;
    std::vector<Word>* stream = nullptr;
    Count requests[3]{}, vertices = 0, transfers = 0, skipped = 0, restored = 0, faults = 0;
    Count partial = 0, raw = 0, expanded = 0, occupied = 0, writes = 0;

    explicit State(std::uint8_t* ptr)
        : ram(ptr),
          base(reinterpret_cast<std::uintptr_t>(ptr) & ~std::uintptr_t(page_size - 1)),
          bias(static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(ptr) - base)) {}

    unsigned page(Word off) const noexcept { return (off + bias) / page_size; }
    unsigned first(unsigned index) const noexcept { return (index * page_size - bias) & ~31u; }
    bool guarded(unsigned i) const noexcept { return pages[i] && pages[i]->guarded; }

    // Provision a bounded working set once. Extra batches, very long strips
    // and readers on earlier timelines can grow it on demand.
    void provision() {
        const unsigned target = std::clamp(layout.bytes / (32 * HostBlock::vertices), 1u, 16u);
        while (pool.size() < target) pool.emplace_back();
    }

    HostRecord* allocate(unsigned count) {
        if (pool.empty())
            provision();
        const auto& block = *pool[current];
        if (block.records.size() == HostBlock::capacity || block.used >= HostBlock::vertices) {
            unsigned remaining = static_cast<unsigned>(pool.size());
            while (remaining) {
                current = (current + 1) % static_cast<unsigned>(pool.size());
                auto& candidate = pool[current];
                if (!candidate->resident && (!open || open->id.block != current) &&
                    candidate->references.load(std::memory_order_acquire) == 1) {
                    if (!candidate->records.empty()) {
                        candidate->recycle();
                        ++reused;
                    }
                    break;
                }
                --remaining;
            }
            if (!remaining) {
                // Limit live arenas even if a consumer stops draining. The
                // original SQ path remains available under pressure.
                if (pool.size() >= 512)
                    throw std::bad_alloc{};
                pool.emplace_back();
                current = static_cast<unsigned>(pool.size() - 1);
            }
        }
        auto& b = *pool[current];
        const RecordId id{static_cast<std::uint16_t>(current),
                          static_cast<std::uint16_t>(b.records.size()), b.generation};
        b.used += count;
        return &b.records.emplace_back(id, &b.arena);
    }
    HostRecord* lookup(RecordId id) const noexcept {
        if (!id.generation)
            return nullptr;
        auto& b = *pool[id.block];
        return id.generation == b.generation ? &b.records[id.index] : nullptr;
    }
    void release(RecordId& id) noexcept {
        if (auto* r = lookup(id)) {
            r->intact = false;
            --pool[id.block]->resident;
        }
        id = {};
    }

    // Start/SetData/SetData is legal. The preceding record is only a hint.
    // DMA must independently observe the previous material at this exact
    // position in the consumed list before a continuation can be submitted.
    const HostRecord* preceding(Word off) const noexcept {
        if (off < 32 || off >= ram_size)
            return nullptr;
        const auto i = page(off - 32);
        if (!guarded(i))
            return nullptr;
        const auto* p = lookup(pages[i]->slots[(off - 32 - first(i)) / 32]);
        return p && p->complete && p->intact && p->start + p->size() * 32 == off ? p : nullptr;
    }

#ifdef DREAM_LAZY_SQ
    bool protect(unsigned index, bool enable) noexcept {
        DWORD old;
        return VirtualProtect(reinterpret_cast<void*>(base + index * page_size), page_size,
                              enable ? PAGE_NOACCESS : PAGE_READWRITE, &old) != 0;
    }

    // Called from a synchronous fault on the guest thread. Do not allocate,
    // log, acquire locks or release shared ownership inside the handler.
    bool expose(unsigned index) noexcept {
        if (!guarded(index) || !protect(index, false))
            return false;
        auto& p = *pages[index];
        p.guarded = false;
        const auto from = first(index) / page_size;
        pages_of_interest[from] -= Watch;
        if (from + 1 < pages_of_interest.size())
            pages_of_interest[from + 1] -= Watch;
        const auto lo = index * page_size - bias;
        const auto hi = lo + page_size;
        std::memcpy(ram + lo, p.background.data(), page_size);
        Word words[8];
        for (unsigned i = 0; i < p.slots.size(); ++i) {
            auto* r = lookup(p.slots[i]);
            if (!r)
                continue;
            release(p.slots[i]);
            const auto off = first(index) + i * 32;
            const auto a = std::max(lo, off), b = std::min(hi, off + 32);
            r->packet((off - r->start) / 32, words);
            std::memcpy(ram + a, reinterpret_cast<const std::uint8_t*>(words) + (a - off), b - a);
            ++restored;
        }
        return true;
    }
    static LONG CALLBACK fault(EXCEPTION_POINTERS* info) noexcept {
        const auto* e = info->ExceptionRecord;
        if (e->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || e->NumberParameters < 2 ||
            e->ExceptionInformation[0] > 1 || !listener)
            return EXCEPTION_CONTINUE_SEARCH;
        auto& s = *listener->state_;
        const auto index = (e->ExceptionInformation[1] - s.base) / page_size;
        if (index >= s.pages.size() || !s.expose(static_cast<unsigned>(index)))
            return EXCEPTION_CONTINUE_SEARCH;
        ++s.faults;
        s.writes += e->ExceptionInformation[0];
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    bool claim(HostRecord* r, unsigned skip = 0) {
        const auto begin = r->start + skip * 32;
        const auto end = r->start + 32 * r->size();
        const auto low = page(begin), high = page(end - 1);
        if (low * page_size < bias || (high + 1) * page_size > ram_size + bias)
            return false;
        // Prepare every page before changing ownership. A failed allocation
        // or protection request leaves the previous guest contents intact.
        for (auto index = low; index <= high; ++index) {
            auto& p = pages[index];
            if (!p) {
                p = std::make_unique<Page>();
                ++occupied;
            }
            if (!p->guarded) {
                std::memcpy(p->background.data(), ram + (index * page_size - bias), page_size);
                if (!protect(index, true))
                    return false;
                p->guarded = true;
                // Guest pages can straddle host pages. Also keep the page of
                // the next packet eligible for a headerless continuation.
                const auto from = first(index) / page_size;
                pages_of_interest[from] += Watch;
                if (from + 1 < pages_of_interest.size())
                    pages_of_interest[from + 1] += Watch;
            }
        }
        auto& block = *pool[r->id.block];
        for (auto index = low; index <= high; ++index) {
            const auto a = std::max(begin, first(index));
            const auto b = std::min(end, (index + 1) * page_size - bias);
            for (auto off = a; off < b; off += 32) {
                auto& owner = pages[index]->slots[(off - first(index)) / 32];
                release(owner);
                owner = r->id;
                ++block.resident;
            }
        }
        return true;
    }
#endif

    // Adjacent non-geometry words remain accessible to other DMA reads
    // without unprotecting a page at every list boundary.
    bool raw_packet(unsigned off, Word* dest, const Word* src) noexcept {
#ifdef DREAM_LAZY_SQ
        const auto a = page(off), b = page(off + 31);
        if (!guarded(a) && !guarded(b))
            return false;
        for (auto i = a; i <= b; ++i) {
            if (!guarded(i))
                continue;
            auto& slot = pages[i]->slots[(off - first(i)) / 32];
            auto* owner = lookup(slot);
            if (src && owner)
                release(slot);
            const auto lo = std::max(off, i * page_size - bias);
            const auto hi = std::min(off + 32, (i + 1) * page_size - bias);
            if (!src && owner) {
                Word words[8];
                owner->packet((off - owner->start) / 32, words);
                std::memcpy(reinterpret_cast<std::uint8_t*>(dest) + (lo - off),
                            reinterpret_cast<const std::uint8_t*>(words) + (lo - off), hi - lo);
                ++partial;
                continue;
            }
            auto* bytes = pages[i]->background.data() + (lo + bias - i * page_size);
            if (src)
                std::memcpy(bytes, reinterpret_cast<const std::uint8_t*>(src) + (lo - off),
                            hi - lo);
            else
                std::memcpy(reinterpret_cast<std::uint8_t*>(dest) + (lo - off), bytes, hi - lo);
        }
        if (a != b && (!guarded(a) || !guarded(b))) {
            const auto mid = b * page_size - bias;
            const auto lo = guarded(a) ? mid : off, hi = guarded(a) ? off + 32 : mid;
            if (src)
                std::memcpy(ram + lo, reinterpret_cast<const std::uint8_t*>(src) + (lo - off),
                            hi - lo);
            else
                std::memcpy(reinterpret_cast<std::uint8_t*>(dest) + (lo - off), ram + lo, hi - lo);
        }
        return true;
#else
        (void)off;
        (void)dest;
        (void)src;
        return false;
#endif
    }
};

HostDraw::HostDraw(mem::DcMemory& memory, bool enable) {
#ifdef DREAM_LAZY_SQ
    if (!enable || listener || DrawTrace::current() || memory.journaling || memory.tracing_writes())
        return;
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    if (info.dwPageSize != page_size)
        return;
    auto state = std::make_unique<State>(memory.ram());
    state->handler = AddVectoredExceptionHandler(1, &State::fault);
    if (!state->handler)
        return;
    state_ = std::move(state);
    route_ = state_.get();
    listener = this;
#else
    (void)memory;
    (void)enable;
#endif
}

HostDraw::~HostDraw() {
#ifdef DREAM_LAZY_SQ
    if (!state_)
        return;
    auto& s = *state_;
    const auto live_restores = s.restored;
    for (unsigned i = 0; i < s.pages.size(); ++i)
        if (s.guarded(i) && !s.expose(i))
            std::terminate();
    listener = nullptr;
    RemoveVectoredExceptionHandler(s.handler);
    std::fprintf(stderr,
                 "AW_U3 source polygon=%llu ex=%llu hex=%llu vertices=%llu "
                 "transfers=%llu bypass_packets=%llu raw_packets=%llu pages=%llu "
                 "faults=%llu writes=%llu restore_slots=%llu partial=%llu "
                 "expanded=%llu teardown_slots=%llu segmented=%llu header=%llu fifo=%llu\n",
                 s.requests[0], s.requests[1], s.requests[2], s.vertices, s.transfers, s.skipped,
                 s.raw, s.occupied, s.faults, s.writes, live_restores, s.partial, s.expanded,
                 s.restored - live_restores, s.continuations, s.prepacked, s.fifo_runs);
    std::fprintf(stderr, "AW_U3 pool layouts=%llu rejected=%llu blocks=%zu recycled=%llu\n",
                 s.layouts, s.rejected, s.pool.size(), s.reused);
#endif
}

HostDraw* HostDraw::current() noexcept {
    return listener;
}

void HostDraw::bind_descriptor(Word descriptor) noexcept {
    // This is only a candidate. inspect() verifies the backlink, flags, pass
    // and RAM bounds. The next render rechecks even an unchanged descriptor.
    if (!state_)
        return;
    auto& s = *state_;
    descriptor_ = descriptor;
    if (Memory::is_fast_ram(descriptor) && s.explicit_config &&
        (descriptor & (ram_size - 1)) == s.explicit_descriptor) {
        refresh_layout(s.explicit_config, s.explicit_spec, descriptor);
        return;
    }
    const VertexLayoutSpec spec{};
    refresh_layout(Memory::is_fast_ram(descriptor) ? descriptor + spec.config_from_descriptor : 0,
                   spec, descriptor);
}

bool HostDraw::configure(Word config, VertexLayoutSpec spec) noexcept {
    if (!state_)
        return false;
    descriptor_ = 0;
    auto& s = *state_;
    s.explicit_config = 0;
    if (!refresh_layout(config, spec, 0))
        return false;
    s.explicit_config = config;
    s.explicit_spec = spec;
    s.explicit_descriptor = s.layout.descriptor;
    return true;
}

bool HostDraw::refresh_layout(Word config, VertexLayoutSpec spec, Word expected) noexcept {
    auto& s = *state_;
    const auto inspect = [&]() -> std::optional<VertexLayout> {
        const Word begin = config & (ram_size - 1);
        if (!spec.config_size || spec.config_size > ram_size - begin)
            return {};
        for (auto i = s.page(begin); i <= s.page(begin + spec.config_size - 1); ++i)
            if (s.guarded(i))
                return {};  // an observation must never expose deferred RAM
        return VertexLayout::inspect({s.ram, ram_size}, config, spec);
    };
    auto layout = inspect();
    if (layout && expected && layout->descriptor != (expected & (ram_size - 1)))
        layout.reset();
    if (layout && layout->offset == s.layout.offset && layout->bytes == s.layout.bytes) {
        s.layout.descriptor = layout->descriptor;
        return true;
    }
    if (s.layout.bytes) {
        for (auto& page : s.pages_of_interest) page &= ~Routing::Registered;
        s.layout = {};
    }
    if (!layout) {
        ++s.rejected;
        return false;
    }
    s.layout = *layout;
    const auto last = (layout->offset + layout->bytes - 1) / page_size;
    for (auto i = layout->offset / page_size; i <= last; ++i)
        s.pages_of_interest[i] |= Routing::Registered;
    ++s.layouts;
    try {
        s.provision();
    } catch (const std::bad_alloc&) {
        // Warming is optional. Producers can fall back on a per-strip basis.
    }
    return true;
}

bool HostDraw::submit(mem::DcMemory& memory, Word offset, Word queue,
                      const std::array<Word, 4>& material, const HostStrip::Queues& before,
                      const std::uint8_t* src, unsigned stride, unsigned count) noexcept {
#ifdef DREAM_LAZY_SQ
    if (!state_ || state_->ram != memory.ram() || offset >= ram_size || (offset & 31) ||
        count < 3 || count >= (ram_size - offset) / 32 || count > 131072 ||
        (stride != 16 && stride != 24 && stride != 28) || !src)
        return false;
    const auto pcw = material[0];
    if (!HostStrip::supported(pcw) || bool(pcw & 8u) != (stride != 16))
        return false;
    try {
        auto* r = state_->allocate(count);
        r->start = offset;
        const auto bank = (queue >> 5) & 1;
        r->material = material;
        std::copy_n(before[bank].data() + 4, 4, r->header_tail.data());
        load_vertices(*r, before, src, count, stride, bank ^ 1, false, 0);
        if (!state_->claim(r))
            return false;
        ++state_->requests[stride == 16 ? 0 : stride == 24 ? 1 : 2];
        state_->vertices += count;
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }
#else
    (void)memory;
    (void)offset;
    (void)queue;
    (void)material;
    (void)before;
    (void)src;
    (void)stride;
    (void)count;
    return false;
#endif
}

void HostDraw::fifo_range(Word offset, unsigned bytes) noexcept {
    if (state_ && bytes && offset < ram_size && bytes <= ram_size - offset)
        for (auto i = offset / page_size; i <= (offset + bytes - 1) / page_size; ++i)
            state_->pages_of_interest[i] |= Routing::Fifo;
}

bool HostDraw::header(Word offset, Word queue, const std::array<Word, 4>& material,
                      const HostStrip::Queues& before) noexcept {
#ifdef DREAM_LAZY_SQ
    if (!state_ || !HostStrip::supported(material[0]) || offset >= ram_size || (offset & 31))
        return false;
    try {
        auto* h = state_->allocate(0);
        h->source = HostStrip::Source::Kamui;
        h->start = offset;
        h->material = material;
        std::copy_n(before[(queue >> 5) & 1].data() + 4, 4, h->header_tail.data());
        h->complete = false;
        if (state_->claim(h)) {
            state_->open = h;
            return true;
        }
    } catch (const std::bad_alloc&) {
        return false;
    }
#else
    (void)offset;
    (void)queue;
    (void)material;
    (void)before;
#endif
    return false;
}

bool HostDraw::submit_vertices(mem::DcMemory& memory, Word offset, Word queue,
                               const HostStrip::Queues& before, const std::uint8_t* src,
                               unsigned stride, unsigned count, Word last_word,
                               bool paired) noexcept {
#ifdef DREAM_LAZY_SQ
    if (!state_ || offset >= ram_size || (offset & 31))
        return false;
    auto& s = *state_;
    const auto* h = s.open;
    const bool continuation =
        !h || h->continuation || !h->intact || h->size() != 1 || h->start + 32 != offset;
    if (continuation)
        h = s.preceding(offset);
    if (!h || !src || s.ram != memory.ram() || count < 3 || count > (ram_size - offset) / 32 ||
        count > 131072 || (stride != 16 && stride != 24 && stride != 28) ||
        bool(h->material[0] & 8u) != (stride != 16))
        return false;
    try {
        auto* r = s.allocate(count);
        r->continuation = continuation;
        r->material = h->material;
        r->start = continuation ? offset : h->start;
        r->guest_packets = continuation ? 0 : h->guest_packets;
        r->source = HostStrip::Source::Segmented;
        r->complete = true;
        // The header is already committed. Keep its own residual lanes even
        // if another user of the queues ran before this SetData call.
        r->header_tail = h->header_tail;
        load_vertices(*r, before, src, count, stride, (queue >> 5) & 1, paired, last_word);
        if (!h->intact || !s.claim(r))
            return false;
        s.open = nullptr;
        ++s.continuations;
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }
#else
    (void)memory;
    (void)offset;
    (void)queue;
    (void)before;
    (void)src;
    (void)stride;
    (void)count;
    (void)last_word;
    (void)paired;
    return false;
#endif
}

bool HostDraw::store_packet(Word offset, const Word* words) noexcept {
    if (!state_ || offset >= ram_size || (offset & 31) || !words)
        return false;
    auto& s = *state_;
#ifdef DREAM_LAZY_SQ
    auto& open = s.open;
    try {
        if (((s.pages_of_interest[offset / page_size] & Routing::Fifo) ||
             offset - s.layout.offset < s.layout.bytes) &&
            HostStrip::supported(words[0])) {
            auto* h = s.allocate(4);
            h->start = offset;
            h->source = HostStrip::Source::Fifo;
            h->guest_packets = 1;
            h->complete = false;
            std::copy_n(words, 4, h->material.data());
            std::copy_n(words + 4, 4, h->header_tail.data());
            h->vertices.reserve(4);
            if (s.claim(h)) {
                open = h;
                return true;
            }
        } else if (words[0] == 0xe0000000u && !open) {
            if (const auto* previous = s.preceding(offset)) {
                open = s.allocate(4);
                open->material = previous->material;
                open->source = HostStrip::Source::Fifo;
                open->start = offset;
                open->vertices.reserve(4);
                open->continuation = true;
                open->complete = false;
            }
        }
        if (open && open->intact && !open->complete && offset == open->start + 32 * open->size() &&
            (words[0] == 0xe0000000u || words[0] == 0xf0000000u)) {
            // An interrupted or unregistered writer still produces real
            // guest PREFs. Import their values exactly once on arrival.
            // Do not claim these as eliminated Ninja work.
            auto& v = open->vertices.emplace_back();
            if (open->vertices.size() > 4)
                ++s.pool[open->id.block]->used;
            std::copy_n(words + 1, 7, v.data());
            if (s.claim(open, open->size() - 1)) {
                ++open->guest_packets;
                if (words[0] == 0xf0000000u) {
                    open->complete = true;
                    open = nullptr;
                }
                return true;
            }
            open->vertices.pop_back();
        }
    } catch (const std::bad_alloc&) {
        // No slot can have changed until all page allocations succeeded.
    }
    open = nullptr;
#endif
    return s.raw_packet(offset, nullptr, words);
}

void HostDraw::read_packet(Word offset, Word* words) noexcept {
    ++state_->raw;
    if (!state_->raw_packet(offset, words, nullptr))
        std::memcpy(words, state_->ram + offset, 32);
}

unsigned HostDraw::transfer(mem::DcMemory& memory, Core& core, Word offset, unsigned available) {
    auto& s = *state_;
    const auto i = s.page(offset);
    if (memory.ram() != s.ram || !s.guarded(i))
        return 0;
    const auto* owner = s.lookup(s.pages[i]->slots[(offset - s.first(i)) / 32]);
    if (!owner || !owner->intact || !owner->complete || owner->vertices.size() < 3 ||
        offset != owner->start || owner->size() > available)
        return 0;
    const auto pos = static_cast<Word>(core.ta.stream.size());
    if (owner->continuation) {
        if (s.active.empty())
            return 0;
        const auto& prev = s.active.back();
        if (prev.word + 8 * prev.strip->size() != pos || prev.strip->material != owner->material)
            return 0;
    }
    auto& spans = s.active.spans_;
    auto& blocks = s.active.blocks_;
    if (spans.size() == spans.capacity())
        spans.reserve(std::max<std::size_t>(64, 2 * spans.size()));
    const auto& block = s.pool[owner->id.block];
    const bool pin = blocks.empty() || blocks.back().ptr != block.ptr;
    if (pin && blocks.size() == blocks.capacity())
        blocks.reserve(std::max<std::size_t>(8, 2 * blocks.size()));
    if (!core.write_native(owner->material[0], static_cast<unsigned>(owner->vertices.size()),
                           owner->continuation))
        return 0;
    if (pin)
        blocks.push_back(block);
    spans.push_back({pos, owner});
    s.prepacked += owner->source == HostStrip::Source::Kamui;
    s.fifo_runs += owner->source == HostStrip::Source::Fifo;
    ++s.transfers;
    s.skipped += owner->size();
    return owner->size();
}

void HostDraw::save_bank(Word isp) {
    state_->saved[isp] = std::move(state_->active);
    discard_active();
}

void HostDraw::discard_active() {
    state_->active.clear();
}

void HostDraw::reset() {
    state_->open = nullptr;
    state_->layout = {};
    state_->explicit_config = 0;
    for (auto& page : state_->pages_of_interest) page &= ~(Routing::Registered | Routing::Fifo);
    discard_active();
    state_->saved.clear();
    end_render();
}

void HostDraw::expand(std::vector<Word>& words, const HostList& list) {
    for (const auto& [pos, r] : list) {
        if (pos > words.size() || r->size() > (words.size() - pos) / 8)
            throw std::logic_error("invalid native TA range");
        for (unsigned i = 0; i < r->size(); ++i) r->packet(i, words.data() + pos + i * 8);
    }
}

void HostDraw::restore_stream(std::vector<Word>& words, Word isp, bool saved) {
    if (!saved)
        expand(words, state_->active);
    else if (auto it = state_->saved.find(isp); it != state_->saved.end())
        expand(words, it->second);
}

void HostDraw::render(std::vector<Word>& words, Word isp, bool saved, bool preserve_saved) {
    auto& s = *state_;
    s.stream = &words;
    if (saved) {
        if (auto it = s.saved.find(isp); it != s.saved.end())
            s.rendering = std::move(it->second);
    } else {
        s.rendering = std::move(s.active);
        discard_active();
    }
    if (!preserve_saved)
        s.saved.erase(isp);
}

void HostDraw::end_render() {
    descriptor_ = 0;
    state_->rendering.clear();
    state_->restored_strips = 0;
    state_->stream = nullptr;
}

const HostList* HostDraw::pending(std::span<const Word> stream) const noexcept {
    const auto& s = *state_;
    if (!s.stream || s.stream->data() != stream.data() || s.stream->size() != stream.size())
        return nullptr;
    return &s.rendering;
}

void HostDraw::require_words() {
    auto& s = *state_;
    if (s.stream && !s.rendering.empty()) {
        expand(*s.stream, s.rendering);
        s.restored_strips = static_cast<unsigned>(s.rendering.size());
        s.expanded += s.rendering.size();
        s.rendering.clear();
    }
}

unsigned HostDraw::expanded_strips() const noexcept {
    return state_->restored_strips;
}

}  // namespace dream::pvr
