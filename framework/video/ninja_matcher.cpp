#include "video/ninja_matcher.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <iterator>
#include <memory_resource>
#include <new>
#include <unordered_map>
#include <utility>
#include <vector>

#include "native/graphics.h"

namespace dream::boot {
namespace {

using Trace = pvr::DrawTrace;
using Word = std::uint32_t;
using Fields = std::span<const Word>;
using Bytes = std::span<const std::byte>;
using Burst = std::array<Word, 8>;
using Vertex = native::sdk::Vertex;
using Format = native::sdk::DrawFormat;
using Issue = NinjaIssue;

constexpr Word kRamMask = 0xffffff;
constexpr Word kDirect = 0xffffffff;
constexpr Word kContinue = 0xe0000000;
constexpr Word kEnd = 0xf0000000;
// Budgets are shared by all live lists and pending writes in this instance.
// A single surviving RAM burst can keep an entire SDK request alive.
constexpr Word kPackets = 131072;
constexpr Word kVertices = 131072;
constexpr Word kPerDraw = 4096;
constexpr Word kSaved = 128;
constexpr Word kDepth = 128;

struct Predicted {
    Word marker;
    Vertex vertex;
};
static_assert(sizeof(Predicted) == sizeof(Burst) && sizeof(Vertex) == 7 * sizeof(Word));

template <typename T>
T read(Bytes data, std::size_t index) {
    T value;
    std::memcpy(&value, data.data() + index * sizeof(T), sizeof(T));
    return value;
}

bool canonical(const Vertex& v, Format format) {
    return (format != Format::Polygon || (!v.u && !v.v)) &&
           (format == Format::TextureHEx || !v.offset_color);
}

// The SDK does not own the unused SQ lanes. Ex leaves the last word
// untouched and an untextured polygon also leaves the UV pair untouched.
bool same_vertex(const Predicted& sdk, const std::byte* actual, Format format) {
    if (format == Format::Polygon)
        return std::memcmp(&sdk, actual, 16) == 0 &&
               std::memcmp(&sdk.vertex.color, actual + 24, 4) == 0;
    if (format == Format::TextureEx)
        return std::memcmp(&sdk, actual, 28) == 0;
    return std::memcmp(&sdk, actual, 32) == 0;
}

enum class Projection { Unseen, Normal, Clip, Clipped };
struct Call;
using Owner = std::shared_ptr<Call>;

// Vertex storage is private to the simulation thread. A list can outlive
// several Render events, so use offsets (stable across growth) and recycle a
// slice only when its last RAM, TA and writer reference is gone.
struct VertexPool {
    struct Slot {
        Predicted sdk;
        Burst sq;
    };
    std::vector<Slot> slots;
    std::array<Word, std::bit_width(4 * kPerDraw)> free{};
    Word held = 0;
    static constexpr Word overflow = ~Word{};

    Word acquire(Word size) {
        const auto capacity = std::bit_ceil(size);
        auto& head = free[std::countr_zero(capacity)];
        if (head) {
            const auto first = head - 1;
            head = slots[first].sdk.marker;
            return first;
        }
        // Limit retained storage. Historic allocations in another size class
        // must not consume the live vertex budget or invalidate other lists.
        const auto first = static_cast<Word>(slots.size());
        if (first > 2 * kVertices - capacity)
            return overflow;
        slots.resize(first + capacity);
        return first;
    }

    void release(Word first, Word size) noexcept {
        if (!size)
            return;
        if (first != overflow) {
            auto& head = free[std::countr_zero(std::bit_ceil(size))];
            slots[first].sdk.marker = head;
            head = first + 1;
        }
        held -= size;
    }
};

struct Call {
    explicit Call(VertexPool& storage) : pool(storage) {}
    ~Call() { pool.release(first, charged); }

    // Clip output replaces all predictions before the first vertex PREF.
    // Ordinal zero lives separately so growing the slice preserves the header.
    void resize(Word size) {
        if (size > charged) {
            if (size - charged > kVertices - pool.held)
                throw Issue::Capacity;
            const auto next = pool.acquire(size);
            if (next == VertexPool::overflow)
                extra = std::make_unique_for_overwrite<VertexPool::Slot[]>(size);
            pool.release(first, charged);
            first = next;
            pool.held += size;
            charged = size;
        }
        length = size;
    }

    std::span<VertexPool::Slot> output() const {
        if (first == VertexPool::overflow)
            return {extra.get(), length};
        return std::span{pool.slots}.subspan(first, length);
    }

    Burst& burst(Word ordinal) { return ordinal ? output()[ordinal - 1].sq : initial; }

    VertexPool& pool;
    std::unique_ptr<VertexPool::Slot[]> extra;
    Word first = 0, length = 0, charged = 0;
    Format format = Format::TextureEx;
    bool begin = false, segmented = false, projected = false, finished = false;
    Issue issue = Issue::None;
    Projection projection = Projection::Unseen;
    Word count = 0, queue = 0, expected = 0, emitted = 0;
    Owner origin;  // Only a segmented Draw references its earlier Begin.
    Burst initial;
    NinjaStrip command{};  // Nonzero count after native emission and SQ validation.
};

// All range coordinates are in 32-byte bursts. first is relative to RAM
// before DMA and to the TA list afterwards. address preserves physical origin.
struct Range {
    Word first, count, ordinal, address;
    Owner call;
    Word end() const { return first + count; }
};

using Ranges = std::vector<Range>;

void insert_burst(Ranges& ranges, std::size_t at, Word first, Word address, const Owner& call,
                  Word ordinal) {
    if (at) {
        auto& last = ranges[at - 1];
        if (last.end() == first && last.call == call && last.ordinal + last.count == ordinal &&
            (last.address == kDirect) == (address == kDirect)) {
            ++last.count;
            return;
        }
    }
    ranges.insert(ranges.begin() + at, Range{first, 1, ordinal, address, call});
}

// Maintain disjoint physical versions. Split only at overwrite and DMA
// boundaries. Indices, unlike iterators, survive a split at a later boundary.
std::size_t split(Ranges& ranges, Word pos) {
    if (ranges.empty() || ranges.back().end() <= pos)
        return ranges.size();
    const auto it = std::lower_bound(ranges.begin(), ranges.end(), pos,
                                     [](const Range& r, Word p) { return r.end() <= p; });
    const auto index = static_cast<std::size_t>(it - ranges.begin());
    if (pos <= it->first)
        return index;
    const auto n = pos - it->first;
    Range tail{pos, it->count - n, it->ordinal + n, pos, it->call};
    it->count = n;
    ranges.insert(it + 1, std::move(tail));
    return index + 1;
}

struct Bank {
    explicit Bank(Word isp = 0, Issue missing = Issue::None) : base(isp), issue(missing) {}
    Word base;
    Issue issue;
    Word packets = 0;
    Ranges ranges;
};

// Walk the selected list once, in word order. TA supplies the addresses and
// validates the contents. The candidate itself only uses SDK and SQ data.
class Submission {
public:
    Submission(NinjaBatch& batch, const Bank& bank, Bytes data)
        : out_(batch), bank_(bank), data_(data) {}

    void verify() {
        if (bank_.packets > out_.words / 8) {
            fail(Issue::Incomplete, out_.words);
            return;
        }
        for (Word pos = 0; pos < out_.words;) {
            const auto pcw = word(pos);
            const auto head = packet(pos);
            if (head && head.ordinal > head.call->length) {
                fail(head.call->issue, pos);
                return;
            }
            if (head && head.marker() != pcw) {
                fail(Issue::Mismatch, pos);
                return;
            }
            if (pcw >> 29 == 0) {
                if (head) {
                    fail(Issue::Incomplete, pos);
                    return;
                }
                if (pcw != 0)
                    covered_ = false;
                pos += 8;
                continue;
            }
            if (pcw >> 29 == 7) {
                fail(head ? Issue::Incomplete : Issue::NoOrigin, pos);
                return;
            }
            // DisplayList::handle_header only sets the current polygon for
            // these 32-byte, packed, unclipped setup packets. There is no
            // pending half, face colour, depth or geometry to carry across
            // an immediate EOL or replacement polygon header.
            if (!head && pos + 8 < out_.words && setup(pcw, word(pos + 8))) {
                pos += 8;
                continue;
            }
            const auto list = (pcw >> 24) & 7u;
            if (pcw >> 29 != 4 || (pcw & 0x30070u) || ((pcw & 8u) && (pcw & 1u)) ||
                (list != 0 && list != 2 && list != 4)) {
                fail(Issue::Unsupported, pos);
                return;
            }
            const Word header = pos;
            pos += 8;
            if (!head) {
                // Bare list setup is common. It cannot identify a Draw and
                // cannot establish full packet coverage for skipping decode.
                if (pos == out_.words || word(pos) >> 29 == 7) {
                    fail(Issue::NoOrigin, header);
                    return;
                }
                covered_ = false;
                continue;
            }
            const Call& call = *head.call;
            const auto format = !(pcw & 8)  ? Format::Polygon
                                : (pcw & 4) ? Format::TextureHEx
                                            : Format::TextureEx;
            if (call.issue != Issue::None) {
                fail(call.issue, header);
                return;
            }
            if (!call.finished || head.ordinal || call.segmented || call.format != format ||
                (call.projected && call.projection == Projection::Unseen)) {
                fail(Issue::Incomplete, header);
                return;
            }
            for (Word i = 1; i < (format == Format::Polygon ? 3u : 4u); ++i) {
                if (head.sq()[i] != word(header + i)) {
                    fail(Issue::Mismatch, header + i);
                    return;
                }
            }
            NinjaStrip strip{};
            strip.header = header;
            std::copy_n(head.sq().begin(), 4, strip.material.begin());
            if (call.begin) {
                if (pos == out_.words || word(pos) >> 29 != 7)
                    covered_ = false;
                while (pos < out_.words && word(pos) >> 29 == 7) {
                    const auto first = packet(pos);
                    if (!first || first.call->origin.get() != head.call) {
                        fail(Issue::NoOrigin, pos);
                        return;
                    }
                    if (!append(*first.call, strip, pos))
                        return;
                }
            } else if (call.projection == Projection::Clip || !call.length) {
                if (!empty(head, pos))
                    return;
            } else if (!append(call, strip, pos)) {
                return;
            }
        }
        if (out_.strips.empty())
            out_.issue = Issue::Empty;
        else
            out_.covered = covered_;
    }

private:
    static bool setup(Word pcw, Word next) {
        if (pcw == 0x818c0002 || pcw == 0x838c0002)
            return next == 0;  // A real modifier vertex must go through TA.
        if (pcw != 0x808c0002 && pcw != 0x828c0002 && pcw != 0x848c0002)
            return false;
        const auto list = (next >> 24) & 7u;
        return !next || (next >> 29 == 4 && (list == 0 || list == 2 || list == 4));
    }

    Word word(Word pos) const { return read<Word>(data_, pos); }

    struct Packet {
        Call* call;
        Word ordinal, address;
        explicit operator bool() const { return call != nullptr; }
        const Burst& sq() const { return call->burst(ordinal); }
        Word marker() const {
            if (call->command.count && ordinal)
                return call->output()[ordinal - (call->segmented ? 0u : 1u)].sdk.marker;
            return sq()[0];
        }
    };

    Packet packet(Word pos) {
        const auto i = pos / 8;
        while (cursor_ < bank_.ranges.size() && bank_.ranges[cursor_].end() <= i) ++cursor_;
        if (cursor_ == bank_.ranges.size() || i < bank_.ranges[cursor_].first)
            return {};
        const auto& r = bank_.ranges[cursor_];
        const Word offset = i - r.first;
        return {r.call.get(), r.ordinal + offset,
                r.address == kDirect ? kDirect : r.address + offset};
    }

    bool fail(Issue reason, Word pos) {
        out_.issue = reason;
        out_.problem_word = pos;
        return false;
    }

    bool empty(const Packet& head, Word& pos) {
        const auto& call = *head.call;
        if ((call.projection != Projection::Clip && call.projection != Projection::Clipped) ||
            pos == out_.words || (word(pos) >> 29 != 0 && word(pos) >> 29 != 4))
            return fail(Issue::Incomplete, pos);
        // Before the clip-output hook, the terminator may also match the
        // pending vertex cursor. In that case require all eight words.
        if (call.emitted != 1) {
            const auto end = packet(pos);
            const Word address = head.address == kDirect ? kDirect : head.address + 1;
            if (call.emitted != 2 || !end || end.call != head.call || end.ordinal != 1 ||
                end.address != address || end.sq()[0] != 0)
                return fail(Issue::Incomplete, pos);
            for (Word i = 0; i < 8; ++i)
                if (word(pos + i) != end.sq()[i])
                    return fail(Issue::Mismatch, pos + i);
            pos += 8;
        }
        if (call.projection == Projection::Clip)
            covered_ = false;
        ++out_.empty_headers;
        return true;
    }

    // The native emitter already produced one complete command. DMA can
    // split, overwrite or reorder it, so prove ownership at each boundary
    // and compare every active word with the final TA before publication.
    bool append_command(const Call& draw, Word header, Word& pos) {
        auto strip = draw.command;
        strip.header = header;
        strip.first = static_cast<Word>(out_.vertices.size());
        Word ordinal = draw.segmented ? 0u : 1u;
        Word through = pos;
        for (const auto& slot : draw.output()) {
            if (pos == out_.words)
                return fail(Issue::Incomplete, pos);
            if (pos == through) {
                const auto src = packet(pos);
                if (src.call != &draw || src.ordinal != ordinal)
                    return fail(Issue::NoOrigin, pos);
                through = bank_.ranges[cursor_].end() * 8;
            }
            if (!same_vertex(slot.sdk, data_.data() + pos * 4, draw.format)) {
                const auto sdk = std::bit_cast<Burst>(slot.sdk);
                for (Word i = 0; i < 8; ++i) {
                    if (draw.format == Format::Polygon && (i == 4 || i == 5))
                        continue;
                    if (word(pos + i) != sdk[i])
                        return fail(Issue::Mismatch, pos + i);
                }
                return fail(Issue::Mismatch, pos);
            }
            out_.vertices.push_back(slot.sdk.vertex);
            ++ordinal;
            pos += 8;
        }
        out_.strips.push_back(strip);
        return true;
    }

    bool append(const Call& draw, NinjaStrip strip, Word& pos) {
        if (draw.issue != Issue::None)
            return fail(draw.issue, pos);
        if (!draw.finished || draw.expected != draw.emitted || draw.length < 3 ||
            (draw.segmented && draw.format != draw.origin->format))
            return fail(Issue::Incomplete, pos);
        if (out_.vertices.empty()) {
            out_.vertices.reserve(bank_.packets);
            out_.strips.reserve(bank_.ranges.size());
        }
        if (draw.command.count)
            return append_command(draw, strip.header, pos);
        Word ordinal = draw.segmented ? 0u : 1u;
        strip.first = static_cast<Word>(out_.vertices.size());
        for (const auto& slot : draw.output()) {
            const auto& expected = slot.sdk;
            if (pos == out_.words)
                return fail(Issue::Incomplete, pos);
            const auto src = packet(pos);
            if (src.call != &draw || src.ordinal != ordinal++)
                return fail(Issue::NoOrigin, pos);
            Burst sdk;
            std::memcpy(sdk.data(), &expected, sizeof(sdk));
            for (Word i = 0; i < 8; ++i) {
                if ((draw.format == Format::Polygon && (i == 4 || i == 5)) ||
                    (draw.format != Format::TextureHEx && i == 7))
                    continue;
                if (src.sq()[i] != sdk[i] || word(pos + i) != sdk[i])
                    return fail(Issue::Mismatch, pos + i);
            }
            out_.vertices.push_back(expected.vertex);
            ++strip.count;
            if (expected.marker == kEnd) {
                out_.strips.push_back(strip);
                strip.first += strip.count;
                strip.count = 0;
            }
            pos += 8;
        }
        return true;
    }

    NinjaBatch& out_;
    const Bank& bank_;
    std::size_t cursor_ = 0;
    Bytes data_;
    bool covered_ = true;
};

}  // namespace

struct NinjaMatcher::State {
    // Bound the cost of edits to out-of-order SQ writes. DMA visits only
    // touched 64 KiB pages, including when crossing the 16 MiB mirror.
    static constexpr Word page_size = 65536 / sizeof(Burst);
    VertexPool pool;
    std::pmr::unsynchronized_pool_resource calls;
    Word saved_packets = 0;
    Word ram_packets = 0;
    bool restored = false;
    Bank active;
    std::unordered_map<Word, Bank> saved;
    std::array<Ranges, (kRamMask + 1) / sizeof(Burst) / page_size> ram;
    Ranges spare;
    std::vector<Owner> stack;
    Owner writer, begin;

    void reset(Word base, Issue missing, bool after_restore = false) {
        writer.reset();
        begin.reset();
        stack.clear();
        for (auto& page : ram) page.clear();
        ram_packets = 0;
        saved.clear();
        saved_packets = 0;
        active = Bank(base, missing);
        pool.slots.clear();
        pool.free.fill(0);
        restored = after_restore;
    }

    void request(Fields m, Bytes data) {
        constexpr Word lengths[] = {4, 4, 5, 6, 5, 7, 3};
        if (m.size() < 3 || m[1] >= std::size(lengths) || m.size() != lengths[m[1]] ||
            (m[1] != 5 && !data.empty()))
            throw Issue::Incomplete;
        if (stack.size() == kDepth)
            throw Issue::Capacity;
        writer.reset();
        stack.emplace_back();
        if (m[1] == 6)
            begin.reset();
        if (m[1] != 4 && m[1] != 5)
            return;
        auto& call = stack.back();
        call = std::allocate_shared<Call>(std::pmr::polymorphic_allocator<Call>(&calls), pool);
        call->begin = m[1] == 4;
        if (call->begin)
            begin = call;
        if (m[3] > static_cast<Word>(Format::Polygon3DEx)) {
            call->issue = Issue::Unsupported;
            return;
        }
        call->projected = m[3] >= static_cast<Word>(Format::Texture3DEx);
        call->format = static_cast<Format>(m[3] % 3);
        if (call->begin) {
            if (call->projected)
                call->issue = Issue::Unsupported;
            return;
        }
        call->count = m[4];
        if (call->count > kPerDraw) {
            call->issue = Issue::Capacity;
            return;
        }
        if (call->count < 3 || data.size() != call->count * sizeof(Vertex)) {
            call->issue = Issue::Incomplete;
            return;
        }
        call->resize(call->count);
        const auto output = call->output();
        for (Word i = 0; i < call->count; ++i) {
            const auto v = read<Vertex>(data, i);
            if (!canonical(v, call->format))
                call->issue = Issue::Mismatch;
            output[i].sdk = {i + 1 == call->count ? kEnd : kContinue, v};
        }
    }

    void destination(Word queue, Word bursts) {
        writer = stack.empty() ? nullptr : stack.back();
        if (!writer)
            return;
        auto& call = *writer;
        if (call.expected || (queue & 0xfc00001fu) != kContinue || !bursts ||
            bursts > (0xe4000000u - queue) / 32 ||
            (bursts != call.count && bursts != call.count + 1)) {
            if (call.issue == Issue::None)
                call.issue = Issue::Incomplete;
            writer.reset();
            return;
        }
        call.queue = queue;
        call.expected = bursts;
        if (bursts == call.count) {
            call.segmented = true;
            call.origin = begin;
            // The material must have been captured before the first SetData
            // burst, even if the guest later reorders RAM ranges in DMA.
            if (!begin || begin->emitted != 1 || begin->expected != 1 || call.projected)
                call.issue = Issue::NoOrigin;
        }
    }

    void projected(Word queue, Word count, Word path, Bytes data) {
        if (!writer || writer->issue != Issue::None)
            return;
        auto& call = *writer;
        if (!call.projected || call.projection != Projection::Unseen || queue != call.queue ||
            call.count != count || call.segmented || path > 2 ||
            call.emitted > (path == 2 ? 0u : 1u) ||
            data.size() != (path == 2 ? 0 : count * sizeof(Vertex)))
            throw Issue::Incomplete;
        if (path == 2) {
            writer.reset();
            return;
        }
        call.projection = path ? Projection::Clip : Projection::Normal;
        const auto output = call.output();
        for (Word i = 0; i < count; ++i) {
            const auto v = read<Vertex>(data, i);
            auto& input = output[i].sdk.vertex;
            if (input.u != v.u || input.v != v.v || input.color != v.color ||
                input.offset_color != v.offset_color)
                call.issue = Issue::Mismatch;
            input = v;
        }
    }

    void clipped(Word queue, Word count, Bytes data) {
        if (!writer || writer->issue != Issue::None)
            return;
        auto& call = *writer;
        if (call.projection != Projection::Clip || queue != call.queue || call.emitted != 1 ||
            count > 4 * (call.count - 2) || count + 1 > (0xe4000000u - queue) / 32 ||
            data.size() != count * sizeof(Predicted))
            throw Issue::Incomplete;
        call.resize(count);
        const auto output = call.output();
        Word length = 0, strips = 0;
        for (Word i = 0; i < count; ++i) {
            auto& p = output[i].sdk;
            p = read<Predicted>(data, i);
            if (!canonical(p.vertex, call.format))
                throw Issue::Mismatch;
            ++length;
            if (p.marker == kEnd && length >= 3) {
                ++strips;
                length = 0;
            } else if (p.marker != kContinue) {
                throw Issue::Incomplete;
            }
        }
        if (length || strips > call.count - 2)
            throw Issue::Incomplete;
        call.expected = count + 1;
        call.projection = Projection::Clipped;
        if (!count)
            writer.reset();
    }

    // TA appends bursts. Unobserved locations remain unowned. Reject a
    // backward cursor even if the bytes at the two locations are identical.
    void extend(Word first, Word count) {
        if (first % 8 || first / 8 < active.packets)
            throw Issue::Incomplete;
        if (count > kPackets - saved_packets || first / 8 > kPackets - saved_packets - count)
            throw Issue::Capacity;
        active.packets = first / 8 + count;
    }

    void write_ram(Word offset, const Owner& call = {}, Word ordinal = 0) {
        if ((offset & 31) || offset > kRamMask)
            throw Issue::Incomplete;
        const Word pos = offset / 32;
        auto& page = ram[pos / page_size];
        const auto at = split(page, pos);
        if (at < page.size() && page[at].first == pos) {
            // An unmatched write invalidates exactly this version, even
            // when the replacement bytes happen to be identical.
            split(page, pos + 1);
            page.erase(page.begin() + at);
            --ram_packets;
        }
        if (!call)
            return;
        if (ram_packets == kPackets)
            throw Issue::Capacity;
        insert_burst(page, at, pos, pos, call, ordinal);
        ++ram_packets;
    }

    void store(Word offset, Word queue, Bytes data, bool direct) {
        if (direct)
            extend(offset, 1);
        if (!writer || queue != writer->queue + 32 * writer->emitted) {
            if (!direct)
                write_ram(offset);
            return;
        }
        const Word ordinal = writer->emitted++;
        // Oversized requests and failed SDK snapshots have no vertex slice.
        // Keep their failed provenance local to the list that consumes it.
        if (ordinal <= writer->length)
            writer->burst(ordinal) = read<Burst>(data, 0);
        else if (writer->issue == Issue::None)
            writer->issue = Issue::Incomplete;
        if (direct)
            insert_burst(active.ranges, active.ranges.size(), offset / 8, kDirect, writer, ordinal);
        else
            write_ram(offset, writer, ordinal);
        if (writer->emitted == writer->expected)
            writer.reset();
    }

    // This runs synchronously inside the native SDK emitter. No RAM view
    // survives the call. Failed proofs reuse the ordinary packet path, with
    // the original failure position and per-packet ownership semantics.
    void native_strip(Word offset, Word queue, Bytes data) {
        if (offset > kRamMask || (offset & 31) || data.empty() || data.size() % sizeof(Burst) ||
            data.size() > kRamMask + 1 - offset)
            throw Issue::Incomplete;
        const auto count = static_cast<Word>(data.size() / sizeof(Burst));
        const auto fallback = [&] {
            for (Word i = 0; i < count; ++i)
                store(offset + 32 * i, queue + 32 * i, data.subspan(32 * i, 32), false);
        };
        if (!writer || writer->issue != Issue::None || writer->begin || writer->emitted ||
            writer->queue != queue || writer->expected != count ||
            writer->length + (writer->segmented ? 0 : 1) != count ||
            (writer->projected && writer->projection != Projection::Normal) ||
            count > kPackets - ram_packets)
            return fallback();

        auto& draw = *writer;
        const auto* vertex = data.data() + (draw.segmented ? 0 : 32);
        for (const auto& slot : draw.output()) {
            if (!same_vertex(slot.sdk, vertex, draw.format))
                return fallback();
            vertex += 32;
        }

        // The SDK slice now also proves the SQ vertices. Keep only the
        // first burst for header lookups, including the inactive word 3.
        draw.initial = read<Burst>(data, 0);
        const auto& header = draw.segmented ? draw.origin->initial : draw.initial;
        std::copy_n(header.begin(), 4, draw.command.material.begin());
        draw.command.count = draw.length;
        draw.emitted = count;
        for (Word ordinal = 0; ordinal < count;) {
            const auto pos = offset / 32 + ordinal;
            const Word n = std::min(count - ordinal, page_size - pos % page_size);
            auto& page = ram[pos / page_size];
            const auto at = split(page, pos);
            if (at < page.size() && page[at].first < pos + n) {
                const auto end = split(page, pos + n);
                for (auto i = at; i < end; ++i) ram_packets -= page[i].count;
                page.erase(page.begin() + at, page.begin() + end);
            }
            page.insert(page.begin() + at, Range{pos, n, ordinal, pos, writer});
            ram_packets += n;
            ordinal += n;
        }
        writer.reset();
    }

    void dma(Word first, Word src, Word count) {
        if ((src & 31u) || src >> 26 != 3 || count > (0x10000000u - src) / 32)
            throw Issue::Incomplete;
        extend(first, count);
        // Each physical RAM version can prove at most one DMA. Ordinary
        // stores can bypass SQ, so verify the resulting TA words at Render.
        Word dest = first / 8;
        while (count && ram_packets) {
            const Word pos = (src & kRamMask) / 32;
            const Word length = std::min(count, page_size - pos % page_size);
            auto& page = ram[pos / page_size];
            const auto from = split(page, pos);
            const auto to = split(page, pos + length);
            for (auto i = from; i < to; ++i) {
                auto& range = page[i];
                range.first = dest + (range.first - pos);
                ram_packets -= range.count;
                active.ranges.push_back(std::move(range));
            }
            page.erase(page.begin() + from, page.begin() + to);
            count -= length;
            src += length * 32;
            dest += length;
        }
    }

    void erase_saved(Word base) {
        const auto it = saved.find(base);
        if (it == saved.end())
            return;
        saved_packets -= it->second.packets;
        saved.erase(it);
    }

    void transition(Word base, Word mode, Word words) {
        if (mode > Trace::LegacyInit)
            throw Issue::Incomplete;
        if (mode == Trace::Init && words) {
            erase_saved(active.base);
            if (saved.size() == kSaved)
                throw Issue::Capacity;
            extend(words, 0);
            saved_packets += words / 8;
            saved.emplace(active.base, std::move(active));
            active.ranges.swap(spare);
        } else {
            // Games can initialize the new list twice before the first DMA.
            active.ranges.clear();
        }
        if (mode != Trace::Clear)
            active.base = base;
        active.packets = 0;
        active.issue = Issue::None;
    }

    void submit(NinjaBatch& out, Fields m, Bytes data) {
        const auto base = m[1], source = m[4];
        Bank selected;
        if (source == Trace::Saved) {
            const auto it = saved.find(base);
            if (it == saved.end()) {
                out.issue = restored ? Issue::Restore : Issue::NoOrigin;
                return;
            }
            selected = std::move(it->second);
            saved_packets -= selected.packets;
            saved.erase(it);
            if (selected.packets * 8 != out.words)
                selected.issue = Issue::Incomplete;
        } else if (source == Trace::Active || source == Trace::Fallback) {
            selected = std::move(active);
            active = Bank(selected.base);
            if (source == Trace::Active)
                erase_saved(base);
        }
        if (source != Trace::Active && source != Trace::Saved)
            out.issue = Issue::Unsupported;
        else if (selected.issue != Issue::None)
            out.issue = selected.issue;
        else if (selected.base != base || base != m[3] || data.size() % sizeof(Burst))
            out.issue = Issue::Incomplete;
        else if (data.size() / sizeof(Burst) > kPackets)
            out.issue = Issue::Capacity;
        else
            Submission(out, selected, data).verify();
        selected.ranges.clear();
        auto& reusable = active.ranges.empty() ? active.ranges : spare;
        // Avoid carrying an exceptionally large buffer into many tiny saved lists.
        if (selected.ranges.capacity() > reusable.capacity() && selected.ranges.capacity() <= 4096)
            reusable.swap(selected.ranges);
    }

    void observe(Trace::Event tag, Fields m, Bytes data) {
        const auto require = [&](std::size_t fields, std::size_t bytes = 0) {
            if (m.size() != fields || data.size() != bytes)
                throw Issue::Incomplete;
        };
        switch (tag) {
            case Trace::Request:
                request(m, data);
                break;
            case Trace::Outcome:
                require(1);
                if (m[0] >= static_cast<Word>(native::sdk::GraphicsOutcome::Count))
                    throw Issue::Incomplete;
                // A discarded stack after a gap can still receive outcomes.
                if (!stack.empty()) {
                    if (stack.back())
                        stack.back()->finished = true;
                    stack.pop_back();
                }
                // A budget fallback may issue all of its PREFs after Outcome.
                break;
            case Trace::Destination:
                require(2);
                destination(m[0], m[1]);
                break;
            case Trace::Projected:
                require(3, data.size());
                projected(m[0], m[1], m[2], data);
                break;
            case Trace::Clipped:
                require(2, data.size());
                clipped(m[0], m[1], data);
                break;
            case Trace::Store:
            case Trace::Direct:
                require(2, sizeof(Burst));
                store(m[0], m[1], data, tag == Trace::Direct);
                break;
            case Trace::NativeStrip:
                require(2, data.size());
                native_strip(m[0], m[1], data);
                break;
            case Trace::Invalidate:
                require(1);
                write_ram(m[0]);
                break;
            case Trace::Dma:
                require(3);
                dma(m[0], m[1], m[2]);
                break;
            case Trace::List:
                require(3);
                transition(m[0], m[1], m[2]);
                break;
            case Trace::Replay:
                reset(active.base, Issue::Gap);
                break;
            case Trace::Gap:
                // A short gap also covers invalid SQ / clip cursors. It
                // does not identify a registration miss or prove overflow.
                reset(active.base, m.size() == 3 ? Issue::NoOrigin : Issue::Gap);
                break;
            case Trace::Restore:
                require(3);
                reset(m[0], m[1] ? Issue::Restore : Issue::None, true);
                break;
            case Trace::Reset:
            case Trace::Finish:
                reset(0, Issue::None);
                break;
            case Trace::VBlank:
            case Trace::Step:
                break;
            default:
                throw Issue::Incomplete;
        }
    }
};

NinjaMatcher::NinjaMatcher() noexcept = default;
NinjaMatcher::~NinjaMatcher() = default;

void NinjaMatcher::event(Trace::Event tag, Fields m, Bytes data) noexcept {
    if (tag == Trace::Render) {
        ++serial_;
        ready_.reset();
    }
    try {
        if (!state_)
            state_ = std::make_unique<State>();
        if (tag != Trace::Render) {
            state_->observe(tag, m, data);
            return;
        }
        auto batch = std::make_shared<NinjaBatch>();
        batch->serial = serial_;
        batch->words = static_cast<Word>(data.size() / sizeof(Word));
        if (m.size() == 5) {
            batch->frame = m[0];
            try {
                state_->submit(*batch, m, data);
            } catch (const std::bad_alloc&) {
                // The list was consumed before allocating candidate storage.
                // Other lists and outstanding RAM versions remain valid.
                batch->issue = Issue::Capacity;
            }
        } else {
            batch->issue = Issue::Incomplete;
            state_->reset(state_->active.base, Issue::Incomplete);
        }
        if (batch->issue != Issue::None) {
            std::vector<NinjaStrip>{}.swap(batch->strips);
            std::vector<Vertex>{}.swap(batch->vertices);
        }
        ready_ = std::move(batch);
    } catch (Issue issue) {
        state_->reset(state_->active.base, issue);
    } catch (...) {
        // No allocation or validation failure may escape into guest execution.
        if (state_)
            state_->reset(state_->active.base, Issue::Capacity);
    }
}

std::shared_ptr<const NinjaBatch> NinjaMatcher::take() noexcept {
    return std::move(ready_);
}

}  // namespace dream::boot
