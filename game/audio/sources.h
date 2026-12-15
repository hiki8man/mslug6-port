#pragma once

#include <cstdint>
#include <initializer_list>

#include "dream/runtime/audio_levels.h"
#include "dream/runtime/memory.h"

namespace dream::mslug6 {

// Read the live banks on the guest thread. The stage bank is replaced in
// place and the same entry number can denote a different sound after a load.
inline AudioSources audio_sources(Memory& memory) {
    AudioSources result;
    const auto field = [&](std::uint32_t base, std::uint32_t offset) {
        if (!Memory::is_fast_ram(base) || (base & 3u) ||
            (base & 0x00ffffffu) > 0x00fffffcu - offset)
            return 0u;
        return memory.read32(base + offset);
    };

    // ADX player -> decoder -> output driver -> left/right wave buffers.
    const auto output = [&](std::uint32_t player) { return field(field(player, 0x0c), 0x38); };
    const auto bgm = output(memory.read32(0x8ce1cb68u));
    result.music = {field(bgm, 0x38), field(bgm, 0x3c)};

    // The second ADX player carries announcements. The two BS35 cues also
    // use this player, but are effects (ADX archive entries 49 and 50).
    const auto player = memory.read32(0x8ce1cb6cu);
    const auto sector = field(field(player, 0x08), 0x10);
    if (sector != 0x57f5 && sector != 0x57f8) {
        const auto speech = output(player);
        result.voices[0] = field(speech, 0x38);
        result.voices[1] = field(speech, 0x3c);
    }

    // One-shot voices (e.g. prisoner thanks) are ADPCM samples mixed into
    // the normal effects banks. Resolve SOSB entries to the actual AICA SA.
    // Reject incomplete headers during DMA and unknown bank layouts.
    std::size_t next = 2;
    const auto bank = [&](std::uint32_t record, unsigned expected_count,
                          std::initializer_list<unsigned> indices) {
        constexpr std::uint32_t sosb = 0x42534f53, sosp = 0x50534f53;
        const auto start = memory.read32(record + 8);
        const auto capacity = memory.read32(record + 12);
        if (memory.read32(record) != sosb || !start || start >= 0x800000 || capacity < 0x40 ||
            capacity > 0x800000 - start)
            return;
        const auto base = 0x00800000u + start;
        const auto size = memory.read32(base + 8);
        if (memory.read32(base) != sosb || memory.read32(base + 12) != expected_count ||
            size < 16 + expected_count * 4 + 0x40 || size > capacity)
            return;

        for (const auto i : indices) {
            const auto offset = memory.read32(base + 16 + i * 4);
            if (offset < 16 + expected_count * 4 || offset > size - 0x40 ||
                memory.read32(base + offset) != sosp)
                continue;
            const auto header = base + offset;
            const auto wave =
                ((memory.read8(header + 4) & 0x7fu) << 16) | memory.read16(header + 6);
            if (wave >= offset + 0x40 && wave < size && next < result.voices.size())
                result.voices[next++] = start + wave;
        }
    };
    // Zero-based OSB indices. Common bank starts at sound ID 49. Include
    // the prisoner lines, player cries, soldier reactions and Ralf/Clark.
    bank(0x8c37c2a4u, 112, {0, 2, 4, 38, 39, 40, 41, 73, 74, 75, 76, 77, 78, 79, 80, 110, 111});
    // Stage 2 villagers and Martian voices, then the stage 5 calls for help.
    bank(0x8c37c2c4u, 20, {2, 6, 7, 8, 9, 10, 11, 12, 13});
    bank(0x8c37c2c4u, 56, {0, 27});
    return result;
}

}  // namespace dream::mslug6
