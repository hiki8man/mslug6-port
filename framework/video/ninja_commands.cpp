#include "video/ninja_commands.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <istream>
#include <limits>
#include <new>
#include <stdexcept>
#include <string_view>
#include <vector>

#include "video/render_sequence.h"

namespace dream::boot {
namespace {
using Word = std::uint32_t;
using Vertex = native::sdk::Vertex;

void get(std::istream& input, void* ptr, std::size_t size) {
    if (!input.read(static_cast<char*>(ptr), static_cast<std::streamsize>(size)))
        throw std::runtime_error("truncated Ninja commands");
}

struct Difference {
    const char* field = "assembly";
    unsigned list = render::kListCount;
    std::size_t index = 0;
};

bool same_geometry(const render::Frame& a, const render::Frame& b, Difference* live = nullptr) {
    const auto fail = [live](const char* field, unsigned list = render::kListCount,
                             std::size_t index = 0) {
        if (live)
            *live = {field, list, index};
        return false;
    };
    if (b.modifiers.size() || b.sprites || b.unknown_parameters || b.dropped_vertices ||
        a.strips != b.strips || a.vertices.size() != b.vertices.size())
        return fail("topology");
    for (unsigned list = 0; list < render::kListCount; ++list) {
        if (a.lists[list].size() != b.lists[list].size())
            return fail("list_size", list);
        for (std::size_t i = 0; i < a.lists[list].size(); ++i) {
            const auto& p = a.lists[list][i];
            const auto& q = b.lists[list][i];
            // An untextured SQ burst leaves TCW undefined. Sprite groups
            // are external display metadata and are absent from AWSEQ001.
            if (p.first != q.first || p.count != q.count || p.pcw != q.pcw || p.isp != q.isp ||
                p.tsp != q.tsp || ((p.pcw & 8) && p.tcw != q.tcw))
                return fail("strip_or_material", list, i);
            if (live && p.sprite_group != q.sprite_group)
                return fail("sprite_group", list, i);
            if (live && (p.tile_clip != q.tile_clip || p.tsp1 != q.tsp1 || p.tcw1 != q.tcw1))
                return fail("clip_or_volume", list, i);
        }
    }
    const auto bits = [](float f) { return std::bit_cast<Word>(f); };
    for (std::size_t i = 0; i < a.vertices.size(); ++i) {
        const auto& v = a.vertices[i];
        const auto& w = b.vertices[i];
        if (bits(v.x) != bits(w.x) || bits(v.y) != bits(w.y) || bits(v.z) != bits(w.z) ||
            bits(v.u) != bits(w.u) || bits(v.v) != bits(w.v) || v.base != w.base ||
            v.offset != w.offset)
            return fail("vertex", render::kListCount, i);
    }
    return (bits(a.min_z) == bits(b.min_z) && bits(a.max_z) == bits(b.max_z)) || fail("depth");
}

template <class ReadVertex>
bool append_strip(render::Frame& frame, const std::array<Word, 4>& material, Word group,
                  std::size_t count, ReadVertex read);

// The directory has already been validated in FIFO order by seal_host_list.
// Keep just the data used by texture selection, projection and sorting on
// the CPU. Both backends can consume the same immutable strips directly.
bool borrow_strip(render::Frame& frame, const std::array<Word, 4>& material, Word group,
                  render::VertexRun run) {
    const auto [pcw, isp, tsp, tcw] = material;
    if (!pvr::HostStrip::supported(pcw) || run.count < 3)
        return false;
    run.pcw = pcw;
    const unsigned list = (pcw >> 24) & 7u;
    render::Polygon p{};
    p.first = static_cast<Word>(frame.borrowed);
    p.count = run.count;
    p.pcw = pcw;
    p.isp = isp;
    p.tsp = tsp;
    p.tcw = tcw;
    p.sprite_group = group;
    if (!frame.borrowed)
        frame.min_z = frame.max_z = std::bit_cast<float>(run.words(0)[2]);
    for (Word i = 0; i < run.count; ++i) {
        const auto* v = run.words(i);
        const auto z = std::bit_cast<float>(v[2]);
        frame.min_z = std::min(frame.min_z, z);
        frame.max_z = std::max(frame.max_z, z);
        p.native_depth = std::max(p.native_depth, z);
        if (pcw & 8) {
            const auto u = std::bit_cast<float>(v[3]), t = std::bit_cast<float>(v[4]);
            p.native_tiles |= render::texture_repeats(u, t);
        }
    }
    frame.runs.push_back(run);
    frame.borrowed += run.count;
    frame.lists[list].push_back(p);
    ++frame.strips;
    return true;
}

bool assemble(render::Frame& frame, const NinjaBatch& batch, std::span<const Word> stream,
              std::span<const Word> groups, bool direct) {
    frame.clear();
    const bool compact = batch.words != stream.size();
    if ((compact && (batch.host.empty() || stream.size() + batch.owned_words != batch.words)) ||
        stream.size() % 8 || batch.strips.empty() || batch.vertices.size() > stream.size() / 8)
        return false;
    const bool packed = batch.from_stream;
    if (packed && !batch.vertices.empty())
        return false;
    if (direct)
        frame.runs.reserve(batch.strips.size());
    else
        frame.vertices.reserve(packed ? batch.words / 8 : batch.vertices.size());
    Word through = 0, skipped = 0;
    auto owned = batch.host.begin();
    for (const auto& strip : batch.strips) {
        if (strip.header % 8 || strip.header >= batch.words)
            return false;
        // Even the unused TCW on an untextured header is visible to patches.
        auto material = strip.material;
        if (batch.host.empty()) {
            if (!(material[0] & 8))
                material[3] = stream[strip.header + 3];
            if (!std::equal(material.begin(), material.end(), stream.data() + strip.header))
                return false;
        }
        const auto index = strip.header / 8;
        const Word group = index < groups.size() ? groups[index] : 0;
        if (owned != batch.host.end() && strip.first == owned->word) {
            const auto& r = *owned++->strip;
            if (strip.count != r.vertices.size() || strip.first < through ||
                strip.first > batch.words || r.size() > (batch.words - strip.first) / 8)
                return false;
            if (direct) {
                if (!borrow_strip(frame, material, group,
                                  {r.vertices.data(), nullptr, strip.count}))
                    return false;
            } else if (!append_strip(frame, material, group, strip.count, [&](std::size_t i) {
                           const auto& v = r.vertices[i];
                           return Vertex{v[0], v[1], v[2], v[3], v[4], v[5], v[6]};
                       }))
                return false;
            through = strip.first + 8 * r.size();
            if (compact)
                skipped += 8 * r.size();
            continue;
        }
        if (packed) {
            if (strip.first % 8 || strip.first <= strip.header || strip.first < through ||
                strip.first > batch.words || strip.count > (batch.words - strip.first) / 8)
                return false;
            through = strip.first + strip.count * 8;
            // CH2 already established strip boundaries. Consume its immutable
            // KMVERTEX payload directly, without per-packet TA dispatch.
            if (through - skipped > stream.size())
                return false;
            const auto* src = stream.data() + (strip.first - skipped);
            if (direct) {
                if (!borrow_strip(frame, material, group, {nullptr, src, strip.count}))
                    return false;
                continue;
            }
            if (!append_strip(frame, material, group, strip.count, [src](std::size_t i) {
                    const auto* p = src + i * 8;
                    return Vertex{p[1], p[2], p[3], p[4], p[5], p[6], p[7]};
                }))
                return false;
            continue;
        }
        if (strip.first != frame.vertices.size() ||
            strip.count > batch.vertices.size() - strip.first)
            return false;
        const auto v = std::span<const Vertex>(batch.vertices).subspan(strip.first, strip.count);
        if (!append_ninja_command(frame, {material, group, v}))
            return false;
    }
    return owned == batch.host.end() && (!compact || skipped == batch.owned_words) &&
           (packed || frame.vertices.size() == batch.vertices.size());
}

template <class ReadVertex>
bool append_strip(render::Frame& frame, const std::array<Word, 4>& material, Word group,
                  std::size_t count, ReadVertex read) {
    const auto [pcw, isp, tsp, tcw] = material;
    const auto list = (pcw >> 24) & 7u;
    const bool texture = (pcw & 8u) != 0;
    const bool offset = texture && (pcw & 4u);
    // Packed colours, one volume, full UV, no user clip. Sprites and
    // modifier volumes have independent topology and cannot enter here.
    if (pcw >> 29 != 4 || (pcw & 0x30070u) || (texture && (pcw & 1u)) ||
        (list != 0 && list != 2 && list != 4) || count < 3 ||
        frame.vertices.size() > std::numeric_limits<Word>::max() ||
        count > std::numeric_limits<Word>::max() - frame.vertices.size())
        return false;
    render::Polygon p{};
    p.first = static_cast<Word>(frame.vertices.size());
    p.count = static_cast<Word>(count);
    p.pcw = pcw;
    p.isp = isp;
    p.tsp = tsp;
    p.tcw = tcw;
    p.sprite_group = group;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& v = read(i);
        const float z = std::bit_cast<float>(v.z);
        if (frame.vertices.empty() && frame.modifiers.empty()) {
            frame.min_z = frame.max_z = z;
        } else {
            frame.min_z = std::min(frame.min_z, z);
            frame.max_z = std::max(frame.max_z, z);
        }
        frame.vertices.push_back({std::bit_cast<float>(v.x), std::bit_cast<float>(v.y), z,
                                  texture ? std::bit_cast<float>(v.u) : 0.f,
                                  texture ? std::bit_cast<float>(v.v) : 0.f, v.color,
                                  offset ? v.offset_color : 0u});
    }
    frame.lists[list].push_back(p);
    ++frame.strips;
    return true;
}
}  // namespace

bool append_ninja_command(render::Frame& frame, const NinjaCommand& command) {
    return append_strip(frame, command.material, command.sprite_group, command.vertices.size(),
                        [&](std::size_t i) -> const Vertex& { return command.vertices[i]; });
}

NinjaFrames::~NinjaFrames() {
    if (native_jobs_)
        std::fprintf(stderr,
                     "AW_U4_QUEUE jobs=%llu mixed=%llu owned=%llu raw=%llu logical_bytes=%llu "
                     "queued_bytes=%llu\n",
                     native_jobs_, mixed_jobs_, owned_, gaps_, logical_ * 4, queued_ * 4);
    if (mode != NinjaMode::Off)
        std::fprintf(stderr,
                     "NINJA video jobs=%llu matched=%llu selected=%llu fast=%llu mismatch=%llu "
                     "submitted=%llu checked=%llu ta_ns=%llu commands_ns=%llu compare_ns=%llu\n",
                     jobs_, matched, selected, fast, mismatch, submitted, checked_, ta_ns_,
                     commands_ns_, compare_ns_);
}

render::Frame& NinjaFrames::decode(render::DisplayList& decoder, std::span<const Word> stream,
                                   std::span<const Word> groups, const NinjaBatch* batch) {
    using Clock = std::chrono::steady_clock;
    const auto elapsed = [](Clock::time_point start) {
        return static_cast<Count>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
    };
    const auto original = [&]() -> render::Frame& {
        decoder.reset();
        if (batch && !batch->host.empty()) {
            const auto restored = batch->expanded(stream);
            decoder.feed_stream(restored.data(), restored.size(), groups);
        } else {
            decoder.feed_stream(stream.data(), stream.size(), groups);
        }
        return decoder.frame();
    };
    chosen_ = false;
    if (mode == NinjaMode::Off)
        return original();
    ++jobs_;
    if (!batch || batch->issue != NinjaIssue::None)
        return original();

    const auto start = Clock::now();
    bool built = false;
    try {
        built = assemble(candidate_, *batch, stream, groups, direct && !batch->host.empty());
    } catch (const std::bad_alloc&) {
        candidate_ = {};
        return original();
    }
    commands_ns_ += elapsed(start);
    // A covered submission was matched to, or indexed directly from, this
    // stream by the producer. Also independently decode
    // the first and every 64th covered submission; never skip after a failure.
    const bool fast_mode =
        mode == NinjaMode::Fast || mode == NinjaMode::Kamui || mode == NinjaMode::Ninja;
    if (!batch->host.empty()) {
        if (!built || mode != NinjaMode::Ninja) {
            ++mismatch;
            candidate_.clear();
            return original();
        }
        ++native_jobs_;
        mixed_jobs_ += batch->raw_strips != 0;
        owned_ += batch->host.size();
        gaps_ += batch->raw_strips;
        logical_ += batch->words;
        queued_ += stream.size();
        ++fast;
    } else if (built && fast_mode && batch->covered && !mismatch && certified_++ % 64) {
        ++fast;
    } else {
        const auto ta = Clock::now();
        auto& reference = original();
        ta_ns_ += elapsed(ta);
        const auto check = Clock::now();
        ++checked_;
        Difference diff;
        const bool equal = built && same_geometry(candidate_, reference, &diff);
        compare_ns_ += elapsed(check);
        if (!equal) {
            if (++mismatch == 1)
                std::fprintf(stderr,
                             "NINJA mismatch submit=%llu frame=%u words=%u "
                             "field=%s list=%u index=%zu\n",
                             static_cast<Count>(batch->serial), batch->frame, batch->words,
                             diff.field, diff.list, diff.index);
            return reference;
        }
    }
    ++matched;
    if (mode == NinjaMode::Verify)
        return decoder.frame();
    chosen_ = true;
    ++selected;
    return candidate_;
}

render::Frame verify_ninja_commands(std::istream& input, const SequenceDraw& draw,
                                    const render::Frame& reference) {
    static_assert(sizeof(Vertex) == 7 * sizeof(Word));
    if constexpr (std::endian::native != std::endian::little)
        throw std::runtime_error("Ninja command replay requires little endian");
    char magic[8];
    Word header[3];
    get(input, magic, sizeof magic);
    get(input, header, sizeof header);
    if (std::string_view(magic, 8) != "AWCM0001" || draw.count != 1 || draw.index ||
        draw.target.texture || draw.frame != header[0] || draw.words.size() != header[1] ||
        header[2] > header[1] / 24)
        throw std::runtime_error("expected Ninja commands for one matching framebuffer submission");

    render::Frame frame;
    std::vector<Vertex> vertices;
    // Bound all allocations by the validated AWSEQ stream, including on x86.
    std::size_t remaining = draw.words.size() / 8;
    for (Word i = 0; i < header[2]; ++i) {
        Word data[10];
        get(input, data, sizeof data);
        if (data[4] || data[5] || data[6] || data[7] || data[9] < 3 || data[9] > remaining)
            throw std::runtime_error("invalid Ninja strip bounds");
        remaining -= data[9];
        vertices.resize(data[9]);
        get(input, vertices.data(), vertices.size() * sizeof(Vertex));
        if (!append_ninja_command(frame, {{data[0], data[1], data[2], data[3]}, data[8], vertices}))
            throw std::runtime_error("unsupported Ninja strip");
    }
    if (input.peek() != std::char_traits<char>::eof() || input.bad())
        throw std::runtime_error("trailing Ninja command data");
    if (!same_geometry(frame, reference))
        throw std::runtime_error("Ninja commands differ from TA geometry or material");
    return frame;
}

}  // namespace dream::boot
