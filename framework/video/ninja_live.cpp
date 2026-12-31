#include "video/ninja_live.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string_view>
#include <utility>

#include "video/host_list.h"
#include "video/kamui_handoff.h"
#include "video/ninja_matcher.h"

namespace dream::boot {
namespace {
using Trace = pvr::DrawTrace;
using Word = std::uint32_t;
}  // namespace

NinjaMode ninja_mode([[maybe_unused]] render::Submission fallback) noexcept {
#ifdef DREAM_NINJA_LIVE
    if (const char* value = std::getenv("AW_NINJA_LIVE")) {
        const std::string_view mode(value);
        if (mode == "verify")
            return NinjaMode::Verify;
        if (mode == "draw")
            return NinjaMode::Draw;
        if (mode == "fast")
            return NinjaMode::Fast;
        if (mode == "kamui")
            return NinjaMode::Kamui;
        if (mode == "ninja")
            return NinjaMode::Ninja;
        if (mode != "off" && mode != "ta")
            std::fprintf(stderr, "Invalid AW_NINJA_LIVE, using TA\n");
        return NinjaMode::Off;
    }
    if (fallback == render::Submission::Kamui)
        return NinjaMode::Kamui;
    if (fallback == render::Submission::Ninja)
        return NinjaMode::Ninja;
#endif
    return NinjaMode::Off;
}

struct NinjaCapture::State {
    NinjaMatcher matcher;
    KamuiHandoff handoff;
    std::shared_ptr<const NinjaBatch> pending;
    std::uintptr_t identity = 0;
    using Count = unsigned long long;
    std::array<Count, static_cast<unsigned>(NinjaIssue::Count)> counts{};
    Count renders = 0, attached = 0, covered = 0, restores = 0, requests = 0, gaps = 0;
    Count unregistered = 0, lost = 0, empty_headers = 0, strips = 0;
    Count transfers = 0, packets = 0, fifo = 0, corrections = 0;
    Count sdk_calls = 0, sdk_batches = 0, sdk_vertices = 0;
    Trace trace;  // Finish must run before the observer state is destroyed.

    explicit State(NinjaMode mode) noexcept : trace(receive, this, mode != NinjaMode::Kamui) {
        if (mode == NinjaMode::Ninja)
            trace.policy(Trace::Policy::NinjaPacked);
        else if (mode == NinjaMode::Kamui)
            trace.policy(Trace::Policy::Kamui);
        else if (mode != NinjaMode::Verify)
            trace.policy(Trace::Policy::Live);
    }

    static void receive(void* user, Trace::Event tag, std::span<const Word> metadata,
                        std::span<const std::byte> data) noexcept {
        auto& s = *static_cast<State*>(user);
        // A submit without a video consumer (prediction, skip, replay) must
        // never be picked up by another render, even for a recycled TA buffer.
        s.pending.reset();
        if (s.trace.kamui()) {
            s.pending = s.handoff.event(s.trace, tag, metadata, data);
            if (tag == Trace::KamuiList) {
                ++s.transfers;
                s.packets += data.size() / 32;
            } else if (tag == Trace::KamuiDirect) {
                ++s.fifo;
            }
        } else {
            s.matcher.event(tag, metadata, data);
        }
        if (tag == Trace::Replay)
            ++s.corrections;
        if (tag == Trace::Request)
            ++s.requests;
        if (tag == Trace::Inputs || tag == Trace::Projected || tag == Trace::PackedStrip)
            ++s.sdk_calls;
        if (tag == Trace::Restore)
            ++s.restores;
        if (tag == Trace::Gap) {
            ++s.gaps;
            if (metadata.size() == 3 && ++s.unregistered == 1)
                std::fprintf(stderr, "NINJA unregistered site=%u kind=%u caller=%08x\n",
                             metadata[0], metadata[1], metadata[2]);
        }
        if (tag != Trace::Render)
            return;
        ++s.renders;
        if (!s.trace.kamui())
            s.pending = s.matcher.take();
        if (!s.pending) {
            ++s.lost;
            return;
        }
        s.empty_headers += s.pending->empty_headers;
        if (s.trace.ninja() && s.pending->covered && !s.pending->from_stream) {
            ++s.sdk_batches;
            s.sdk_vertices += s.pending->vertices.size();
        }
        s.strips += s.pending->strips.size();
        s.identity = reinterpret_cast<std::uintptr_t>(data.data());
        s.covered += s.pending->covered;
        const auto issue = s.pending->issue;
        if (++s.counts[static_cast<unsigned>(issue)] == 1 && issue != NinjaIssue::None &&
            issue != NinjaIssue::Empty)
            std::fprintf(stderr, "NINJA first issue=%u submit=%llu frame=%u word=%u words=%u\n",
                         static_cast<unsigned>(issue), static_cast<Count>(s.pending->serial),
                         s.pending->frame, s.pending->problem_word, s.pending->words);
    }

    ~State() {
        if (trace.ninja())
            std::fprintf(stderr,
                         "NINJA sdk calls=%llu batches=%llu vertices=%llu "
                         "ch2_packets=%llu ch2_runs=%llu sq_packets=%llu sq_runs=%llu\n",
                         sdk_calls, sdk_batches, sdk_vertices, trace.bulk.ch2_packets,
                         trace.bulk.ch2_runs, trace.bulk.sq_packets, trace.bulk.sq_runs);
        const auto count = [this](NinjaIssue i) { return counts[static_cast<unsigned>(i)]; };
        std::fprintf(stderr,
                     "NINJA live renders=%llu requests=%llu gaps=%llu restores=%llu attached=%llu "
                     "matched=%llu covered=%llu empty=%llu unsupported=%llu missing=%llu "
                     "incomplete=%llu restore=%llu capacity=%llu mismatch=%llu "
                     "unregistered=%llu gap_submits=%llu lost=%llu empty_headers=%llu strips=%llu "
                     "corrections=%llu kamui_transfers=%llu kamui_packets=%llu kamui_fifo=%llu\n",
                     renders, requests, gaps, restores, attached, count(NinjaIssue::None), covered,
                     count(NinjaIssue::Empty), count(NinjaIssue::Unsupported),
                     count(NinjaIssue::NoOrigin), count(NinjaIssue::Incomplete),
                     count(NinjaIssue::Restore), count(NinjaIssue::Capacity),
                     count(NinjaIssue::Mismatch), unregistered, count(NinjaIssue::Gap), lost,
                     empty_headers, strips, corrections, transfers, packets, fifo);
    }
};

NinjaCapture::NinjaCapture(NinjaMode mode) noexcept {
    // An explicitly installed binary diagnostic takes precedence.
    if (mode != NinjaMode::Off && !Trace::current())
        state_.reset(new (std::nothrow) State(mode));
}

NinjaCapture::~NinjaCapture() = default;

std::shared_ptr<const NinjaBatch> NinjaCapture::take(std::span<const Word> stream) noexcept {
    if (auto* host = pvr::HostDraw::current()) {
        try {
            if (auto batch = seal_host_list(*host, stream))
                return batch;
        } catch (const std::bad_alloc&) {
            // The sparse guest stream already has room for all original words.
        }
        host->require_words();
        return {};
    }
    auto* trace = Trace::current();
    auto* s = trace ? static_cast<State*>(trace->context(State::receive)) : nullptr;
    if (!s || !s->pending)
        return {};
    auto batch = std::move(s->pending);
    if (batch->words != stream.size() ||
        s->identity != reinterpret_cast<std::uintptr_t>(stream.data()))
        return {};
    ++s->attached;
    return batch;
}

}  // namespace dream::boot
