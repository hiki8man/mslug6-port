#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <span>
#include <vector>

#include "dream/runtime/pvr/vertex_layout.h"

namespace dream::mem {
class DcMemory;
}

namespace dream::pvr {
class Core;

// One immutable draw. Retain the residual header lanes for guest readback,
// save-state or diagnostic requests. No packet markers here.
struct HostStrip {
    using Word = std::uint32_t;
    using Queues = std::array<std::array<Word, 8>, 2>;
    using Vertex = std::array<Word, 7>;
    std::array<Word, 4> material;
    enum class Source { Ninja, Segmented, Kamui, Fifo };
    Source source = Source::Ninja;
    Word guest_packets = 0;
    bool complete = true;
    bool continuation = false;
    std::array<Word, 4> header_tail{};
    Word start;
    std::pmr::vector<Vertex> vertices;
    explicit HostStrip(std::pmr::memory_resource* pool) : vertices(pool) {}
    static bool supported(Word pcw) noexcept;
    void packet(unsigned i, Word* words) const noexcept;
    unsigned size() const noexcept {
        return (continuation ? 0u : 1u) + static_cast<unsigned>(vertices.size());
    }
};

struct HostSpan {
    std::uint32_t word;
    const HostStrip* strip;
};

struct HostRecord;
struct HostBlock;

// The queue copies spans and pins their backing blocks. It never dereferences
// the producer's RAM slots or accesses the producer's allocator.
class HostList {
public:
    auto begin() const noexcept { return spans_.begin(); }
    auto end() const noexcept { return spans_.end(); }
    bool empty() const noexcept { return spans_.empty(); }
    auto size() const noexcept { return spans_.size(); }
    const HostSpan& front() const noexcept { return spans_.front(); }
    const HostSpan& back() const noexcept { return spans_.back(); }
    const HostSpan& operator[](std::size_t i) const noexcept { return spans_[i]; }
    void clear() noexcept {
        spans_.clear();
        blocks_.clear();
    }

private:
    friend class HostDraw;
    // One owner in the pool plus a reference per live list segment. Readers
    // can outlive the producer, which needs an acquire before recycling.
    struct BlockRef {
        HostBlock* ptr;
        BlockRef();
        BlockRef(const BlockRef&) noexcept;
        BlockRef(BlockRef&&) noexcept;
        BlockRef& operator=(BlockRef) noexcept;
        ~BlockRef();
        HostBlock* operator->() const noexcept { return ptr; }
        HostBlock& operator*() const noexcept { return *ptr; }
    };
    std::vector<BlockRef> blocks_;
    std::vector<HostSpan> spans_;
};

// Scoped to a single offline machine and its guest thread. Production is
// optional. The guest RAM barrier must be installed before accepting a strip.
class HostDraw {
public:
    using Word = std::uint32_t;
    explicit HostDraw(mem::DcMemory& memory, bool enable);
    ~HostDraw();
    HostDraw(const HostDraw&) = delete;
    HostDraw& operator=(const HostDraw&) = delete;
    static HostDraw* current() noexcept;

    // Called at a verified Ninja binding. A separate system-configuration
    // binding may also register an explicit address and layout.
    void observe_descriptor(Word descriptor) noexcept {
        if (descriptor != descriptor_)
            bind_descriptor(descriptor);
    }
    bool configure(Word config, VertexLayoutSpec spec = {}) noexcept;
    bool may_store_packet(Word offset) const noexcept {
        return route_ && offset < (1u << 24) &&
               (route_->pages_of_interest[offset >> 12] || route_->open);
    }

    bool submit(mem::DcMemory& memory, Word offset, Word queue, const std::array<Word, 4>& material,
                const HostStrip::Queues& before, const std::uint8_t* src, unsigned stride,
                unsigned count) noexcept;
    bool store_packet(Word offset, const Word* words) noexcept;
    bool header(Word offset, Word queue, const std::array<Word, 4>& material,
                const HostStrip::Queues& before) noexcept;
    void fifo_range(Word offset, unsigned bytes) noexcept;
    bool submit_vertices(mem::DcMemory& memory, Word offset, Word queue,
                         const HostStrip::Queues& before, const std::uint8_t* src, unsigned stride,
                         unsigned count, Word last_word, bool paired = true) noexcept;
    void read_packet(Word offset, Word* words) noexcept;
    unsigned transfer(mem::DcMemory& memory, Core& core, Word offset, unsigned available);
    void save_bank(Word isp);
    void discard_active();
    void reset();
    void restore_stream(std::vector<Word>& words, Word isp, bool saved);
    void render(std::vector<Word>& words, Word isp, bool saved, bool preserve_saved = false);
    void end_render();
    // Consumers must either take ownership or require a real stream before
    // passing the list to a traditional renderer or external observer.
    const HostList* pending(std::span<const Word> stream) const noexcept;
    void require_words();
    unsigned expanded_strips() const noexcept;
    static void expand(std::vector<Word>& words, const HostList& list);

private:
    struct Routing {
        // Upper bits count guarded host pages covering each guest page (0..2).
        enum : unsigned char { Registered = 1, Fifo = 2, Watch = 4 };
        std::array<unsigned char, 4096> pages_of_interest{};
        HostRecord* open = nullptr;
    };
    void bind_descriptor(Word descriptor) noexcept;
    bool refresh_layout(Word config, VertexLayoutSpec spec, Word expected) noexcept;
    Word descriptor_ = 0;
    Routing* route_ = nullptr;
    struct State;
    std::unique_ptr<State> state_;
};
}  // namespace dream::pvr
