#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <vector>

#include "native/sdk.h"

namespace dream::boot {

// One simulation timeline. Commands are built in SDK order, bound to physical
// slots at PREF, then consumed in CH2 order. Nothing here belongs in a save.
class NinjaInputs {
    using Word = std::uint32_t;
    using Fields = std::span<const Word>;
    using Bytes = std::span<const std::byte>;
    using Vertex = native::sdk::Vertex;
    static constexpr Word kContinue = 0xe0000000, kEnd = 0xf0000000;
    static constexpr Word kLimit = 131072;

public:
    struct Command {
        Word marker;
        Vertex vertex;

        // Compare only lanes consumed by the material. Untextured SQs retain
        // stale UV lanes and plain TextureEx does not supply a second colour.
        bool matches(const std::byte* actual, Word pcw) const noexcept {
            if (!(pcw & 8u))
                return !std::memcmp(this, actual, 16) &&
                       !std::memcmp(&vertex.color, actual + 24, 4);
            return !std::memcmp(this, actual, pcw & 4u ? 32 : 28);
        }
    };
    static_assert(sizeof(Command) == 32);

    // A candidate is created at the SDK entry, before the first PREF.
    // A reordered or split transfer may still need individual packets.
    struct Run {
        std::uint8_t count = 0;
        bool packed = false;
    };

    void cancel() noexcept {
        pending_.clear();
        next_ = consumed_ = 0;
        header_ = false;
        run_ = {};
    }

    void start(Fields m, Bytes data, bool projected) {
        cancel();
        if (m.size() != 3)
            return;
        const Word stride = projected ? 28 : m[1];
        const bool packed = !projected && stride == sizeof(Command) && m[2] == 1;
        if ((!packed && stride != 16 && stride != 24 && stride != 28) || data.size() % stride ||
            data.size() / stride > kLimit ||
            (projected && (m[2] > 1 || m[1] != data.size() / stride)))
            return;
        next_ = m[0];
        header_ = projected || m[2];
        // A partly visible triangle gets a new set of vertices from the
        // near-plane clipper after the material has already been emitted.
        if (projected && m[2])
            return;
        pending_.resize(data.size() / stride);
        if (pending_.size() >= 3 && pending_.size() < kPerPage)
            run_ = {static_cast<std::uint8_t>(pending_.size()), packed};
        if (packed) {
            // The native emitter already inserted markers and normalized
            // the unused colour. Do not reconstruct the strip from RAM.
            if (!data.empty())
                std::memcpy(pending_.data(), data.data(), data.size());
            return;
        }
        const auto* src = data.data();
        for (auto& output : pending_) {
            output.marker = kContinue;
            if (stride == 16) {
                std::memcpy(&output.vertex.x, src, 12);
                std::memcpy(&output.vertex.color, src + 12, 4);
            } else {
                std::memcpy(&output.vertex, src, stride);
            }
            src += stride;
        }
        if (!pending_.empty())
            pending_.back().marker = kEnd;
    }

    void clipped(Fields m, Bytes data) {
        if (m.size() != 2 || m[0] + 32 != next_ || header_ || m[1] > kLimit ||
            data.size() != m[1] * 32u) {
            cancel();
            return;
        }
        consumed_ = 0;
        run_ = {};  // a near-plane clip may split one command into several
        pending_.resize(m[1]);
        if (!data.empty())
            std::memcpy(pending_.data(), data.data(), data.size());
    }

    // The original SDK material depends on the active context and SQ
    // residue. Use its emitted header once. Vertex lanes always come from
    // the independent input above, even for non-contiguous UTLB mappings.
    const Command* direct(Word queue, const std::byte* data, Command& material) noexcept {
        if (queue != next_) {
            cancel();
            return nullptr;
        }
        next_ += 32;
        if (header_) {
            header_ = false;
            std::memcpy(&material, data, 16);
            return material.marker >> 29 == 4 ? &material : nullptr;
        }
        return consumed_ < pending_.size() ? &pending_[consumed_++] : nullptr;
    }

    void bind(Fields m, Bytes data) {
        if (m.size() != 2 || m[0] % 32 || data.size() % 32 || m[0] >= (1u << 24) ||
            data.size() > (1u << 24) - m[0])
            return cancel();
        if (next_ != m[1])
            cancel();
        bind_slots(m[0] / 32, static_cast<Word>(data.size() / 32), data.data(),
                   std::as_bytes(std::span{pending_}));
        if (consumed_ == pending_.size()) {
            pending_.clear();
            consumed_ = 0;
            run_ = {};
        }
    }

    // The emitter has already flushed the whole contiguous strip. Consume
    // its immutable stack snapshot now, without staging a second copy or
    // retaining any borrowed pointer in the speculative state.
    void bind_packed(Fields m, Bytes vertices) {
        cancel();
        if (m.size() != 6 || m[0] % 32 || m[0] >= (1u << 24) || vertices.size() % 32 ||
            vertices.size() < 3 * 32 || vertices.size() >= kPerPage * 32 ||
            vertices.size() + 32 > (1u << 24) - m[0])
            return;
        header_ = true;
        run_ = {static_cast<std::uint8_t>(vertices.size() / 32), true};
        next_ = m[1];
        bind_slots(m[0] / 32, run_.count + 1, std::as_bytes(m.subspan(2)).data(), vertices);
        consumed_ = 0;
        run_ = {};
    }

    const Command* find(Word slot, Run& run) const noexcept {
        if (slot / kPerPage >= pages_.size())
            return nullptr;
        const auto& page = pages_[slot / kPerPage];
        if (!page)
            return nullptr;
        run = page->runs[slot % kPerPage];
        return &page->commands[slot % kPerPage];
    }

private:
    void bind_slots(Word slot, Word remaining, const std::byte* material, Bytes vertices) {
        if (pages_.empty())
            pages_.resize((1u << 19) / kPerPage);
        while (remaining) {
            auto& page = pages_[slot / kPerPage];
            if (!page)
                page = std::make_shared<Page>();
            else if (page.use_count() != 1)
                page = std::make_shared<Page>(*page);
            const auto index = slot % kPerPage;
            auto* entry = page->commands.data() + index;
            const auto count = std::min(remaining, kPerPage - index);
            auto* runs = page->runs.data() + index;
            std::fill_n(runs, count, Run{});
            Word first = 0;
            if (header_) {
                header_ = false;
                std::memcpy(entry, material, 16);
                if (entry->marker >> 29 != 4)
                    entry->marker = 0;
                first = 1;
            }
            const auto available = static_cast<Word>(vertices.size() / sizeof(Command)) - consumed_;
            const auto n = std::min(count - first, available);
            if (n) {
                // Only the first physical vertex slot owns the range.
                // The rest may arrive as individual stores or be remapped.
                // The FIFO consumer verifies each vertex and ownership bit.
                if (!consumed_ && index + first + run_.count <= kPerPage)
                    runs[first] = run_;
                std::memcpy(entry + first, vertices.data() + consumed_ * sizeof(Command),
                            n * sizeof(Command));
            }
            for (Word i = first + n; i < count; ++i) entry[i].marker = 0;
            consumed_ += n;
            next_ += count * 32;
            slot += count;
            remaining -= count;
        }
    }

    static constexpr Word kPerPage = 256;
    struct Page {
        std::array<Command, kPerPage> commands;
        std::array<Run, kPerPage> runs;
    };
    // Only touched pages exist. Speculative timelines share untouched pages.
    std::vector<std::shared_ptr<Page>> pages_;
    std::vector<Command> pending_;
    Run run_;
    Word next_ = 0, consumed_ = 0;
    bool header_ = false;
};

}  // namespace dream::boot
