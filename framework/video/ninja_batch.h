#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

#include "dream/runtime/pvr/host_draw.h"

#include "native/sdk.h"

namespace dream::boot {

enum class NinjaMode { Off, Verify, Draw, Fast, Kamui, Ninja };

enum class NinjaIssue : std::uint8_t {
    None,
    Empty,
    Unsupported,
    NoOrigin,
    Incomplete,
    Restore,
    Capacity,
    Mismatch,
    Gap,
    Count
};

// The header position indexes the original stream, in words. Tag lookup
// happens after the game captures its metadata on the simulation thread.
struct NinjaStrip {
    std::array<std::uint32_t, 4> material{};
    std::uint32_t header = 0;
    std::uint32_t first = 0;
    std::uint32_t count = 0;
};

// Immutable once handed to a video job. No guest pointers, trace storage or
// references to another timeline survive publication.
struct NinjaBatch {
    std::uint64_t serial = 0;
    std::uint32_t frame = 0;
    std::uint32_t words = 0;
    std::uint32_t empty_headers = 0;
    NinjaIssue issue = NinjaIssue::None;
    bool covered = false;
    // Kamui indexes the video job's own TA words. Other producers index
    // vertices. No second copy of the submitted parameter list is needed.
    bool from_stream = false;
    std::uint32_t problem_word = 0;
    std::vector<NinjaStrip> strips;
    std::vector<native::sdk::Vertex> vertices;
    pvr::HostList host;  // also used for a deferred raw frame capture
    std::uint32_t raw_strips = 0;
    std::uint32_t owned_words = 0;

    // Keep logical FIFO positions in the directory, including tags and
    // inherited headers. Only the job's storage of the gaps changes.
    using Word = std::uint32_t;
    void copy_stream(std::span<const Word> source, std::vector<Word>& out, bool compact) const {
        out.clear();
        out.reserve(compact ? words - owned_words : words);
        std::size_t from = 0;
        for (const auto& [pos, strip] : host) {
            if (from != pos)
                out.insert(out.end(), source.begin() + from, source.begin() + pos);
            from = pos + strip->size() * 8;
            if (!compact)
                out.resize(from);
        }
        if (from < source.size())
            out.insert(out.end(), source.begin() + from, source.end());
    }

    // Snapshot / replay diagnostics must see the exact original list, not
    // the queue's representation. No guest memory is needed at this point.
    std::vector<Word> expanded(std::span<const Word> stream) const {
        std::vector<Word> out;
        if (stream.size() == words) {
            out.assign(stream.begin(), stream.end());
        } else {
            if (owned_words > words || stream.size() != words - owned_words)
                throw std::logic_error("malformed native queue payload");
            out.resize(words);
            std::size_t from = 0, gap = 0;
            for (const auto& [pos, strip] : host) {
                const auto count = pos - from;
                if (count) {
                    std::copy_n(stream.begin() + gap, count, out.begin() + from);
                    gap += count;
                }
                from = pos + strip->size() * 8;
            }
            if (from < words)
                std::copy(stream.begin() + gap, stream.end(), out.begin() + from);
        }
        if (!host.empty())
            pvr::HostDraw::expand(out, host);
        return out;
    }
};

}  // namespace dream::boot
