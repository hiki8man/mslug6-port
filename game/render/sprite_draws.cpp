#include "game/render/sprite_draws.h"

#include <array>
#include <atomic>
#include <unordered_map>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/memory.h"

namespace dream::mslug6 {
namespace {

constexpr std::uint32_t kSortedSprites = 0x8c3869d8u;
constexpr std::uint32_t kRecordSize = 104;
constexpr std::uint32_t kListWriteCursor = 0x8c3656b0u;
constexpr std::size_t kQuadWords = 40;
constexpr std::size_t kRecentQuads = 8192;
constexpr std::uint32_t kTexturedQuad = 0x828c000au;

struct Submission {
    std::uint32_t group;
    std::uint64_t ordinal;
};

std::atomic<bool> enabled = false;
thread_local std::uint32_t group = 0, unfiltered_depth = 0, next_group = 1;
thread_local std::array<std::uint32_t, 2048> slots{};
thread_local std::uint64_t ordinal = 0;
thread_local std::array<std::uint64_t, kRecentQuads> recent{};
thread_local std::unordered_map<std::uint64_t, Submission> submissions;

std::uint32_t* sprite_slot(std::uint32_t record) noexcept {
    const auto offset = record - kSortedSprites;
    const auto slot = offset / kRecordSize;
    return offset % kRecordSize == 0 && slot < slots.size() ? &slots[slot] : nullptr;
}

bool sprite_header(std::uint32_t pcw, std::uint32_t tcw) noexcept {
    return pcw == kTexturedQuad && ((tcw >> 27) & 7u) == 5u;
}

// The sprite writer builds 32-byte PVR packets in RAM using the store queues. The
// DMA later submits the entire list to the TA. Hash the completed packets so the
// marks follow that list even when the game switches between its two buffers.
template <class ReadWord>
std::uint64_t signature(ReadWord read) {
    std::uint64_t hash = 14695981039346656037ull;
    for (std::size_t i = 0; i < kQuadWords; ++i) {
        // Header padding has no effect on the draw.
        if (i < 4 || i >= 8)
            hash = (hash ^ read(i)) * 1099511628211ull;
    }
    return hash;
}

}  // namespace

SpriteGroup::SpriteGroup() noexcept : previous_(group) {
    group = enabled.load(std::memory_order_relaxed) ? next_group++ : 0;
}

SpriteGroup::~SpriteGroup() {
    group = previous_;
}

UnfilteredLayer::UnfilteredLayer() noexcept {
    ++unfiltered_depth;
}

UnfilteredLayer::~UnfilteredLayer() {
    --unfiltered_depth;
}

void mark_sprite(std::uint32_t record) noexcept {
    // Preserve the two low pass bits reserved by existing captures and saves.
    if (auto* slot = sprite_slot(record))
        *slot = unfiltered_depth ? 0 : group * 4u;
}

void submit_sprite(Memory& memory, std::uint32_t record) noexcept {
    auto* slot = sprite_slot(record);
    if (!slot)
        return;
    const auto sprite = *slot;
    *slot = 0;
    if (!sprite || !enabled.load(std::memory_order_relaxed))
        return;

    const auto cursor = memory.read32(kListWriteCursor);
    if (!Memory::is_fast_ram(cursor))
        return;
    const auto end = memory.read32(cursor);
    if ((end & 0xff00001fu) != 0xe0000000u || (end & 0x00ffffffu) < kQuadWords * 4u)
        return;
    const auto start =
        (0x8c000000u | (end & 0x00ffffffu)) - static_cast<std::uint32_t>(kQuadWords * 4);
    const auto read = [&](std::size_t word) {
        return memory.read32(start + static_cast<std::uint32_t>(word * 4));
    };
    if (!sprite_header(read(0), read(3)) || (read(32) >> 28) != 15u)
        return;
    const auto hash = signature(read);
    const auto index = static_cast<std::size_t>(ordinal % recent.size());
    if (ordinal >= recent.size()) {
        const auto old = submissions.find(recent[index]);
        if (old != submissions.end() && old->second.ordinal == ordinal - recent.size())
            submissions.erase(old);
    }
    recent[index] = hash;
    submissions.insert_or_assign(hash, Submission{sprite, ordinal++});
}

void enable_sprite_tags(bool value) noexcept {
    enabled.store(value, std::memory_order_relaxed);
}

void capture_sprite_state(Checkpoint& slot) {
    // Unsubmitted quads still in guest RAM must retain their sprite filter tags.
    slot.keep(group);
    // The former pass field is reserved. Host call scopes end before a checkpoint.
    slot.value(std::uint32_t{});
    slot.keep(next_group, slots, ordinal, recent);
    const auto count = slot.count(submissions.size(), kRecentQuads);
    decltype(submissions) saved;
    auto it = submissions.cbegin();
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto key = slot.value(slot.reading() ? std::uint64_t{} : it->first);
        const auto src = slot.reading() ? Submission{} : it->second;
        const Submission value{slot.value(src.group), slot.value(src.ordinal)};
        slot.require(saved.emplace(key, value).second);
        if (!slot.reading())
            ++it;
    }
    slot.remember(submissions, std::move(saved));
}

std::vector<std::uint32_t> capture_sprite_tags(std::span<const std::uint32_t> stream) {
    std::vector<std::uint32_t> tags;
    if (!enabled.load(std::memory_order_relaxed) || submissions.empty())
        return tags;
    for (std::size_t i = 0; i + kQuadWords <= stream.size(); i += 8) {
        if (!sprite_header(stream[i], stream[i + 3]) || (stream[i + 32] >> 28) != 15u)
            continue;
        const auto hash = signature([&](std::size_t word) { return stream[i + word]; });
        if (const auto found = submissions.find(hash); found != submissions.end()) {
            // Older snapshots may still contain a queued shadow pass.
            if (found->second.group & 3u)
                continue;
            if (tags.empty())
                tags.resize(stream.size() / 8);
            tags[i / 8] = found->second.group;
        }
    }
    return tags;
}

}  // namespace dream::mslug6
