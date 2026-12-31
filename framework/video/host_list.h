#pragma once

#include <algorithm>
#include <memory>
#include <span>

#include "dream/runtime/pvr/host_draw.h"

#include "video/ninja_batch.h"

namespace dream::boot {

// Use consumption order, not SDK call order. Skip every owned draw as a
// single range. Only gaps are inspected for list controls and raw strips.
// Unknown formats need the complete original list, never a partial draw.
inline std::shared_ptr<const NinjaBatch> seal_host_list(pvr::HostDraw& host,
                                                        std::span<const std::uint32_t> words) {
    using Word = std::uint32_t;
    const auto* list = host.pending(words);
    if (!list || list->empty())
        return {};
    auto batch = std::make_shared<NinjaBatch>();
    auto next = list->begin();
    std::array<Word, 4> material{};
    batch->strips.reserve(list->size());
    batch->from_stream = true;  // raw gaps only; owned spans are immutable
    Word header = 0;
    bool have_material = false;
    bool modifier = false;
    for (Word pos = 0; pos < words.size();) {
        if (next != list->end() && next->word == pos) {
            if (modifier)
                return {};
            const auto& r = *next++->strip;
            if (r.size() > (words.size() - pos) / 8)
                return {};
            batch->owned_words += r.size() * 8;
            if (!r.continuation)
                header = pos;
            else if (!have_material || material != r.material)
                return {};
            batch->strips.push_back(
                {r.material, header, pos, static_cast<Word>(r.vertices.size())});
            // SetData may emit several strips under one header. A subsequent
            // guest vertex run inherits the material and the sprite group.
            material = r.material;
            have_material = true;
            pos += r.size() * 8;
            continue;
        }
        const auto gap = next == list->end() ? words.size() : next->word;
        if (gap > words.size() || gap < pos + 8)
            return {};
        const Word pcw = words[pos];
        if (!pcw) {
            modifier = have_material = false;
        } else if (modifier) {
            return {};
        } else if (pcw == 0x818c0002 || pcw == 0x838c0002) {
            modifier = true;
            have_material = false;
        } else if (pvr::HostStrip::supported(pcw)) {
            header = pos;
            std::copy_n(words.data() + pos, 4, material.data());
            have_material = true;
        } else if (pcw == 0xe0000000u && have_material) {
            const auto start = pos;
            while (pos + 8 <= gap && words[pos] == 0xe0000000u) pos += 8;
            const auto count = 1 + (pos - start) / 8;
            if (pos + 8 > gap || words[pos] != 0xf0000000u || count < 3)
                return {};
            batch->strips.push_back({material, header, start, count});
            ++batch->raw_strips;
        } else {
            return {};
        }
        pos += 8;
    }
    if (next != list->end() || batch->strips.empty())
        return {};
    batch->covered = true;
    batch->words = static_cast<Word>(words.size());
    batch->host = *list;
    return batch;
}

}  // namespace dream::boot
