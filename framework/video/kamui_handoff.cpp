#include "video/kamui_handoff.h"

#include <cstdio>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <utility>

#include "video/ninja_inputs.h"

namespace dream::boot {
namespace {
using Trace = pvr::DrawTrace;
using Word = std::uint32_t;
using Fields = std::span<const Word>;
using Bytes = std::span<const std::byte>;
using Issue = NinjaIssue;
constexpr Word kWords = 131072 * 8;
constexpr Word kBanks = 128;

// The SDK writes packed lists to guest RAM. CH2 owns ordering, including
// split transfers, not the order in which the drawing functions ran.
struct List {
    NinjaBatch batch;
    NinjaStrip strip;
    Word runs = 0, run_vertices = 0, packed_runs = 0;
    bool material = false, modifier_setup = false, has_vertices = false;

    void fail(Issue issue, Word pos) {
        if (batch.issue == Issue::None) {
            batch.issue = issue;
            batch.problem_word = pos;
        }
    }

    // Accept one whole SDK strip in FIFO order. A range hint avoids a page
    // lookup and TA dispatch per vertex, but is never evidence of ownership.
    // If part of the range has changed, leave the old packet path to decide
    // whether this is a valid new layout or a reason to discard the batch.
    bool append_run(const Trace& trace, Word slot, const std::byte* p,
                    const NinjaInputs::Command* commands, NinjaInputs::Run run) {
        const Word pcw = strip.material[0];
        const bool full = (pcw & 12u) == 12u;
        if (!trace.owned_run(slot, run.count) ||
            (full && std::memcmp(commands, p, run.count * sizeof(*commands))))
            return false;
        for (unsigned i = 0; i < run.count; ++i) {
            const Word marker = i + 1 == run.count ? 0xf0000000u : 0xe0000000u;
            if (commands[i].marker != marker || (!full && !commands[i].matches(p + i * 32, pcw)))
                return false;
        }
        const auto first = static_cast<Word>(batch.vertices.size());
        for (unsigned i = 0; i < run.count; ++i) batch.vertices.push_back(commands[i].vertex);
        batch.strips.push_back({strip.material, strip.header, first, run.count});
        has_vertices = true;
        ++runs;
        run_vertices += run.count;
        packed_runs += run.packed;
        return true;
    }

    void packet(Word pos, const std::byte* p, bool owned, const NinjaInputs::Command* command) {
        Word pcw;
        std::memcpy(&pcw, p, sizeof(pcw));
        if (command && command->marker != pcw)
            return fail(Issue::Mismatch, pos);
        if (pcw == 0xe0000000 || pcw == 0xf0000000) {
            if (!material || !owned)
                return fail(Issue::NoOrigin, pos);
            if (!strip.count)
                strip.first = command ? static_cast<Word>(batch.vertices.size()) : pos;
            if (command) {
                if (!command->matches(p, strip.material[0]))
                    return fail(Issue::Mismatch, pos);
                batch.vertices.push_back(command->vertex);
            }
            has_vertices = true;
            ++strip.count;
            if (pcw == 0xf0000000) {
                if (strip.count < 3)
                    return fail(Issue::Incomplete, pos);
                batch.strips.push_back(strip);
                strip.count = 0;
            }
            return;
        }
        if (strip.count || (modifier_setup && pcw))
            return fail(Issue::Incomplete, pos);
        if (material && !has_vertices)
            ++batch.empty_headers;
        material = modifier_setup = has_vertices = false;
        if (!pcw)
            return;
        // Empty list prologues emitted outside Ninja own no geometry. An
        // actual modifier, Sprite, clip change or extended packet falls back.
        if (pcw == 0x818c0002 || pcw == 0x838c0002) {
            modifier_setup = true;
            return;
        }
        const Word list = (pcw >> 24) & 7u;
        if (pcw >> 29 != 4 || (pcw & 0x30070u) || ((pcw & 9u) == 9u) ||
            (list != 0 && list != 2 && list != 4))
            return fail(Issue::Unsupported, pos);
        if (!owned) {
            if (pcw != 0x808c0002 && pcw != 0x828c0002 && pcw != 0x848c0002)
                fail(Issue::NoOrigin, pos);
            return;
        }
        material = true;
        strip.header = pos;
        if (command && std::memcmp(command, p, 16))
            return fail(Issue::Mismatch, pos);
        std::memcpy(strip.material.data(),
                    command ? reinterpret_cast<const std::byte*>(command) : p, 16);
    }

    void append(const Trace& trace, Trace::Event source, Fields m, Bytes data, Word budget,
                NinjaInputs* inputs) {
        if (batch.issue != Issue::None)
            return;
        if (m.size() != 2 || (source != Trace::KamuiList && data.size() != 32))
            return fail(Issue::Incomplete, 0);
        const auto first = m[0];
        if (first != batch.words || data.empty() || data.size() % 32)
            return fail(Issue::Incomplete, first);
        constexpr Word ram_slots = 0x1000000 / 32;
        if (source == Trace::KamuiList &&
            (m[1] >= ram_slots || data.size() / 32 > ram_slots - m[1]))
            return fail(Issue::Incomplete, first);
        if (first > budget || data.size() > (budget - first) * sizeof(Word))
            return fail(Issue::Capacity, first);
        // The FIFO is append-only until a traced list boundary. CH2 lends
        // exactly the suffix it committed, after all per-packet callbacks.
        // No pointer into the FIFO or the speculative SDK pages escapes.
        batch.words += static_cast<Word>(data.size() / sizeof(Word));
        // Immediate FIFO bursts have no RAM slots. Only a matching
        // destination cursor can authorize their geometry. An unowned
        // setup or EOL packet is still checked in its original position.
        if (source != Trace::KamuiList) {
            const bool owned = source == Trace::KamuiDirect;
            NinjaInputs::Command header{};
            const auto* command =
                inputs && owned ? inputs->direct(m[1], data.data(), header) : nullptr;
            if (inputs && owned && !command)
                return fail(Issue::NoOrigin, first);
            return packet(first, data.data(), owned, command);
        }
        for (Word pos = first; pos < batch.words && batch.issue == Issue::None; pos += 8) {
            const auto slot = m[1] + (pos - first) / 8;
            const bool owned = trace.owned(slot);
            NinjaInputs::Run run;
            const auto* command = inputs && owned ? inputs->find(slot, run) : nullptr;
            if (inputs && owned && (!command || !command->marker))
                return fail(Issue::NoOrigin, pos);
            const auto* p = data.data() + (pos - first) * sizeof(Word);
            if (run.count && material && !strip.count && run.count <= (batch.words - pos) / 8 &&
                append_run(trace, slot, p, command, run)) {
                pos += (run.count - 1) * 8;
                continue;
            }
            packet(pos, p, owned, command);
        }
    }
};
}  // namespace

struct KamuiHandoff::State {
    std::optional<NinjaInputs> inputs;
    List active;
    Word base = 0;
    Word held = 0;
    bool known = false;
    std::unordered_map<Word, List> saved;

    void reset(Word isp, Issue issue) {
        inputs.reset();
        saved.clear();
        held = 0;
        base = isp;
        known = issue == Issue::None;
        active = {};
        active.batch.issue = issue;
    }

    void erase(Word isp) {
        if (auto found = saved.find(isp); found != saved.end()) {
            held -= found->second.batch.words;
            saved.erase(found);
        }
    }

    void transition(Fields m) {
        if (m.size() != 3 || m[1] > Trace::LegacyInit)
            return reset(0, Issue::Incomplete);
        // Replay can hide a bank switch. Never save the next list under
        // an inferred old base, even if the word counts happen to match.
        if (m[1] == Trace::Init && m[2] && known) {
            erase(base);
            if (saved.size() >= kBanks)
                return reset(m[0], Issue::Capacity);
            if (m[2] != active.batch.words)
                active.fail(Issue::Incomplete, m[2]);
            held += active.batch.words;
            saved.emplace(base, std::move(active));
        }
        active = {};
        if (m[1] != Trace::Clear) {
            base = m[0];
            known = m[1] == Trace::Init;
        }
    }

    void submit(NinjaBatch& out, Fields m, Bytes data, Totals& totals) {
        if (m.size() != 5) {
            reset(0, Issue::Incomplete);
            out.issue = Issue::Incomplete;
            return;
        }
        List list;
        if (m[4] == Trace::Saved) {
            auto found = saved.find(m[1]);
            if (found == saved.end()) {
                out.issue = Issue::NoOrigin;
                return;
            }
            held -= found->second.batch.words;
            list = std::move(found->second);
            saved.erase(found);
        } else {
            list = std::exchange(active, List{});
            if (m[4] == Trace::Active)
                erase(m[1]);
            if (m[4] != Trace::Active || m[1] != base)
                list.fail(Issue::Unsupported, 0);
            if (m[4] == Trace::Active || m[4] == Trace::Fallback) {
                base = m[1];
                known = true;
            }
        }
        // Select the same ISP bank as STARTRENDER. A missing FIFO range
        // or an incomplete strip invalidates the entire submission.
        if (m[1] != m[3] || list.strip.count || list.modifier_setup ||
            list.batch.words * sizeof(Word) != data.size())
            list.fail(Issue::Incomplete, 0);
        if (list.batch.strips.empty())
            list.fail(Issue::Empty, 0);
        if (list.batch.issue != Issue::None) {
            out.issue = list.batch.issue;
            out.problem_word = list.batch.problem_word;
            return;
        }
        out = std::move(list.batch);
        totals.runs += list.runs;
        totals.vertices += list.run_vertices;
        totals.packed += list.packed_runs;
        out.from_stream = !inputs;
        out.covered = true;
    }
};

// One local branch only. Discard restores exactly the devices at its fork.
// A real history rewind must never recover commands from another timeline.
struct KamuiHandoff::Preview {
    State original;
    Trace::Cursor cursor;
    bool active = false, restored = false;
};

KamuiHandoff::KamuiHandoff() noexcept = default;
KamuiHandoff::~KamuiHandoff() {
    if (totals_.runs)
        std::fprintf(stderr, "NINJA entry runs=%llu vertices=%llu packed=%llu\n", totals_.runs,
                     totals_.vertices, totals_.packed);
}

std::shared_ptr<const NinjaBatch> KamuiHandoff::event(Trace& trace, Trace::Event tag, Fields m,
                                                      Bytes data) noexcept {
    try {
        if (!state_)
            state_ = std::make_unique<State>();
        auto& s = *state_;
        if (trace.ninja() && !s.inputs)
            s.inputs.emplace();
        switch (tag) {
            case Trace::Destination:
            case Trace::Request:
                if (s.inputs)
                    s.inputs->cancel();
                break;
            case Trace::Inputs:
            case Trace::Projected:
                if (s.inputs)
                    s.inputs->start(m, data, tag == Trace::Projected);
                break;
            case Trace::Clipped:
                if (s.inputs)
                    s.inputs->clipped(m, data);
                break;
            case Trace::Store:
            case Trace::NativeStrip:
                if (s.inputs)
                    s.inputs->bind(m, data);
                break;
            case Trace::PackedStrip:
                if (s.inputs)
                    s.inputs->bind_packed(m, data);
                break;
            case Trace::PreviewBegin:
                if (!preview_)
                    preview_ = std::make_unique<Preview>();
                preview_->original = s;
                preview_->cursor.save(trace);
                preview_->active = true;
                preview_->restored = false;
                break;
            case Trace::PreviewDiscard:
                if (preview_ && preview_->active && preview_->restored) {
                    s = std::move(preview_->original);
                    preview_->cursor.restore(trace);
                    preview_->active = false;
                } else {
                    preview_.reset();
                    trace.clear_cursor();
                    s.reset(s.base, Issue::Restore);
                }
                break;
            case Trace::KamuiList:
            case Trace::KamuiDirect:
            case Trace::Direct:
                s.active.append(trace, tag, m, data, kWords - s.held,
                                s.inputs ? &*s.inputs : nullptr);
                break;
            case Trace::List:
                s.transition(m);
                break;
            case Trace::Render: {
                auto batch = std::make_shared<NinjaBatch>();
                s.submit(*batch, m, data, totals_);
                batch->serial = ++serial_;
                batch->frame = m.empty() ? 0 : m[0];
                batch->words = static_cast<Word>(data.size() / sizeof(Word));
                return batch;
            }
            case Trace::Restore:
                if (preview_ && preview_->active) {
                    if (m.size() == 3 && m[0] == preview_->original.base &&
                        m[1] == preview_->original.active.batch.words && !preview_->restored)
                        preview_->restored = true;
                    else
                        preview_.reset();
                }
                s.reset(m.size() == 3 ? m[0] : 0,
                        m.size() != 3 || m[1] ? Issue::Restore : Issue::None);
                s.known = m.size() == 3;
                break;
            case Trace::Reset:
            case Trace::Finish:
                preview_.reset();
                s.reset(0, Issue::None);
                break;
            case Trace::Replay:
                if (preview_ && preview_->active)
                    preview_.reset();
                [[fallthrough]];
            case Trace::Gap:
                s.reset(s.base, Issue::Gap);
                break;
            case Trace::Dma:
                s.active.fail(Issue::Unsupported, 0);
                break;
            default:
                break;
        }
    } catch (...) {
        // Host allocation failure cannot interrupt an emulated DMA or draw.
        trace.clear_cursor();
        preview_.reset();
        state_.reset();
    }
    return {};
}
}  // namespace dream::boot
