#pragma once

#include <array>
#include <bitset>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/memory.h"
#include "dream/runtime/pvr/core.h"

namespace dream::mslug6::p2 {

// MS6 initializes its two NJS_TEXLISTs at 0x8c0ce918. Never redirect a
// guest cache lookup: even one different cache hit changes the timing.
struct TextureGroups {
    using Word = std::uint32_t;
    static constexpr Word slots = 2048;
    static constexpr Word base = 0x206000;
    static constexpr Word tile_bytes = 128;
    static constexpr Word end = base + 2 * slots * tile_bytes;
    static constexpr bool is_tile(Word addr) {
        return addr >= base && addr < end && (addr - base) % tile_bytes == 0;
    }

    struct Ref {
        Word offset;
        Word palette;
        std::array<std::uint8_t, tile_bytes> bytes;
        std::array<Word, 16> colors;
    };
    struct Watch {
        std::vector<Ref> refs;
    };

    pvr::Core* core = nullptr;
    mem::DcMemory* memory = nullptr;
    bool protect = false;
    std::map<Word, Watch> pending;
    std::vector<Ref> submitting;
    std::vector<pvr::Core::TextureRange> ranges;

    void clear() {
        pending.clear();
        submitting.clear();
        ranges.clear();
    }

    static Word offset(Word tcw) { return (tcw << 3) & (mem::DcMemory::kVramSize - 1); }

    // ISP bases are 32-byte aligned. Bit zero distinguishes a saved list from
    // a new active list at the same address. Discarding a list retires its data.
    void list_change(Word isp, pvr::Core::ListChange change) {
        using Change = pvr::Core::ListChange;
        switch (change) {
            case Change::SaveActive:
                pending.erase(isp | 1u);
                if (auto item = pending.extract(isp); !item.empty()) {
                    item.key() |= 1u;
                    pending.insert(std::move(item));
                }
                break;
            case Change::DropActive:
                pending.erase(isp);
                break;
            case Change::DropSaved:
                pending.erase(isp | 1u);
                break;
            case Change::Reset:
                clear();
                break;
        }
    }

    void preserve(Memory& m) {
        if (!core || !memory)
            return;
        // Verify both NJS_TEXLISTs. The two 16x16 PAL4 pools have fixed
        // capacity. A bit per live descriptor avoids a hash allocation per tile.
        std::bitset<slots * 2> owners;
        for (unsigned bank = 0; bank < 2; ++bank) {
            const auto list = 0x8c6f9d24u + 8 * bank;
            const auto entries = m.read32(list);
            if (entries != 0x8c6edd24u + bank * 12 * slots || m.read32(list + 4) != slots)
                return;
            for (unsigned i = 0; i < slots; ++i) {
                const auto surface = m.read32(entries + 12 * i + 8);
                if (!Memory::is_fast_ram(surface) || !Memory::is_fast_ram(surface + 4) ||
                    (surface & 3u))
                    return;
                const auto addr = offset(m.read32(surface + 4));
                if (is_tile(addr))
                    owners.set((addr - base) / tile_bytes);
            }
        }
        core->visit_pending_streams([&](Word isp, bool saved, const auto& words) {
            const auto key = isp | static_cast<Word>(saved);
            // A queued list can span more than one subsequent preparation.
            if (pending.contains(key))
                return;
            Watch watch;
            unsigned list = 7;
            bool long_vertex = false;
            for (std::size_t i = 0; i + 8 <= words.size(); i += 8) {
                const auto pcw = words[i];
                const auto kind = pcw >> 29;
                if (kind == pvr::kEndOfList) {
                    list = 7;
                    long_vertex = false;
                    continue;
                }
                if (kind == pvr::kVertex) {
                    if (long_vertex)
                        i += 8;
                    continue;
                }
                if (kind != pvr::kPolygonOrModVol && kind != pvr::kSprite)
                    continue;
                const auto tsp = words[i + 2];
                const auto tcw = words[i + 3];
                if (list == 7)
                    list = (pcw >> 24) & 7u;
                const bool modifier = kind == pvr::kPolygonOrModVol && (list & 1u);
                long_vertex = modifier || kind == pvr::kSprite || pvr::Ta::vertex_is_64(pcw);
                if (kind == pvr::kPolygonOrModVol && !modifier && pvr::Ta::header_is_64(pcw))
                    i += 8;
                if (modifier || !(pcw & 8u) || (tcw >> 27) != 5 || (tsp & 0x3fu) != 9)
                    continue;
                const auto addr = offset(tcw);
                if (!is_tile(addr) || !owners.test((addr - base) / tile_bytes))
                    continue;
                auto& ref = watch.refs.emplace_back();
                ref.offset = addr;
                ref.palette = 0x1000u + ((tcw >> 21) & 63u) * 64;
                std::memcpy(ref.bytes.data(), memory->vram() + addr, ref.bytes.size());
                std::memcpy(ref.colors.data(), core->reg_block() + ref.palette / 4, 64);
            }
            if (!watch.refs.empty())
                pending.emplace(key, std::move(watch));
        });
    }

    pvr::Core::TextureRanges submitted(Word isp, bool saved, bool screen) {
        const auto it = pending.find(isp | static_cast<Word>(saved));
        if (it == pending.end())
            return {};
        auto& watch = it->second;
        ranges.clear();
        submitting = std::move(watch.refs);
        for (const auto& ref : submitting) {
            if (std::memcmp(ref.bytes.data(), memory->vram() + ref.offset, ref.bytes.size())) {
                if (protect && screen)
                    ranges.push_back({ref.offset, ref.bytes});
            }
            if (std::memcmp(ref.colors.data(), core->reg_block() + ref.palette / 4, 64)) {
                if (protect && screen) {
                    const auto* data = reinterpret_cast<const std::uint8_t*>(ref.colors.data());
                    ranges.push_back({ref.palette, {data, 64}, true});
                }
            }
        }
        pending.erase(it);
        return ranges;
    }

    // This optional extension follows all existing sprite state. A legacy slot
    // ends right there. Do not append an empty record or reuse stale references.
    void capture(Checkpoint& slot) {
        if (slot.reading() ? slot.try_read_tail([] {}) : (!protect || pending.empty())) {
            slot.on_restore([this] { clear(); });
            return;
        }
        constexpr Word tag = 0x31585450u;  // PTX1
        slot.require(slot.value(tag) == tag);
        static_assert(sizeof(Ref) == 200);
        const auto n = slot.count(pending.size(), 16);
        std::map<Word, Watch> saved;
        auto i = pending.begin();
        for (unsigned entry = 0; entry < n; ++entry) {
            const bool read = slot.reading();
            const auto isp = slot.value(read ? 0u : i->first);
            Checkpoint::require(!(isp & ~0x00ffffe1u) && !saved.contains(isp));
            auto& watch = saved[isp];
            watch.refs = slot.sequence<Ref>(read ? watch.refs : i->second.refs);
            for (const auto& ref : watch.refs)
                Checkpoint::require(is_tile(ref.offset) && ref.palette >= 0x1000 &&
                                    ref.palette <= 0x1fc0 && !(ref.palette & 63u));
            if (!read) {
                ++i;
            }
        }
        slot.on_restore([this] { clear(); });
        if (protect)
            slot.remember(pending, std::move(saved));
    }
};

}  // namespace dream::mslug6::p2
