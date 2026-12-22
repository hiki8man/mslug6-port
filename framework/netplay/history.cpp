#include "netplay/history.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <deque>
#include <stdexcept>
#include <vector>

#include "dream/runtime/maple/maple.h"
#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/mem/write_watch.h"

namespace dream::netplay {
namespace {
using mem::Bank;
using mem::DcMemory;
using Byte = std::uint8_t;
using Word = std::uint32_t;
constexpr unsigned chunk = 64;
constexpr unsigned page = 16384;

// Device images contain large unchanged spans. Share
// equal pages with the previous step, without changing the disk slot format.
struct Devices {
    std::vector<Checkpoint::Image> pages;
    std::size_t size;

    Devices(const Checkpoint::Image& image, const Devices* previous) : size(image->size()) {
        for (std::size_t off = 0; off < size; off += page) {
            const auto* p = image->data() + off;
            const auto n = std::min<std::size_t>(page, size - off);
            if (previous && off / page < previous->pages.size()) {
                const auto& old = previous->pages[off / page];
                if (old->size() == n && !std::memcmp(p, old->data(), n)) {
                    pages.push_back(old);
                    continue;
                }
            }
            pages.push_back(std::make_shared<Checkpoint::Buffer>(p, p + n));
        }
    }
    Checkpoint::Image image() const {
        auto data = std::make_shared<Checkpoint::Buffer>();
        data->reserve(size);
        for (const auto& p : pages) data->insert(data->end(), p->begin(), p->end());
        return data;
    }

    bool correct_buttons(const StepInfo& step, Inputs corrected) {
        // Both pads expose these bits only through GetCondition. Coin mutates
        // board state at the latch (including the kD recording alias).
        constexpr Word allowed = maple::kA | maple::kB | maple::kC | maple::kX | maple::kY |
                                 maple::kZ | maple::kStart | maple::kUp | maple::kDown |
                                 maple::kLeft | maple::kRight;
        constexpr Word lr = maple::kLeft | maple::kRight;
        constexpr Word ud = maple::kUp | maple::kDown;
        const auto& offsets = step.buttons;
        using Buttons = std::uint16_t;
        if (corrected == step.keys || offsets[0] >= offsets[1] ||
            offsets[1] - offsets[0] < sizeof(Buttons))
            return false;

        // Validate both old latches before replacing either shared page.
        for (unsigned i = 0; i < 2; ++i) {
            const auto old = step.keys[i], next = corrected[i];
            if (((old | next) & ~allowed) || (old != next && !step.unread[i]) ||
                (next & lr) == lr || (next & ud) == ud)
                return false;
            const auto off = offsets[i];
            if (off >= size || sizeof(Buttons) > size - off || off % page > page - sizeof(Buttons))
                return false;
            Buttons stored;
            std::memcpy(&stored, pages[off / page]->data() + off % page, sizeof(stored));
            if (stored != static_cast<Buttons>(~old))
                return false;
        }

        std::shared_ptr<Checkpoint::Buffer> copy;
        for (unsigned i = 0; i < 2; ++i) {
            if (step.keys[i] == corrected[i])
                continue;
            const auto off = offsets[i];
            auto& dst = pages[off / page];
            if (copy != dst) {
                copy = std::make_shared<Checkpoint::Buffer>(*dst);
                dst = copy;
            }
            const auto value = static_cast<Buttons>(~corrected[i]);
            std::memcpy(copy->data() + off % page, &value, sizeof(value));
        }
        return true;
    }
};

template <unsigned N>
struct Block {
    Bank bank;
    Word offset;
    Byte bytes[N];
};
struct Reference {
    Word vram, ram;
};
struct Entry {
    Ticket ticket;
    Devices devices;
    // Undo data for the transition *into* this state.
    std::vector<Block<chunk>> raw;
    std::vector<Reference> references;
    StepInfo step{};
};
}  // namespace

struct History::Impl : mem::WriteWatch {
    DcMemory& memory;
    std::array<Byte, DcMemory::kRamSize / block> saved_ram{};
    Byte* banks[3];
    std::vector<std::uint64_t> seen[3];
    std::vector<Block<block>> scratch;
    std::deque<Entry> entries;
    std::uint64_t serial = 0;

    // Hints can be stale after a rewind. Only an exact end-of-step byte
    // comparison can turn one into a reference.
    UploadProbe probe;
    std::vector<Word> sources;
    struct Hint {
        Word vram;
        Upload upload;
    };
    std::vector<Hint> pending;

    Impl(DcMemory& m, UploadProbe fn)
        : memory(m), banks{m.ram(), m.vram(), m.aram()}, probe(std::move(fn)) {
        constexpr Word sizes[]{DcMemory::kRamSize, DcMemory::kVramSize, DcMemory::kAramSize};
        for (unsigned i = 0; i < 3; ++i) {
            seen[i].resize(sizes[i] / block / 64);
            ranges[i] = {banks[i], sizes[i], seen[i].data()};
        }
        if (probe)
            sources.resize(DcMemory::kVramSize / chunk, UINT32_MAX);
    }

    void capture(Bank bank, unsigned index) override {
        auto& rec = scratch.emplace_back();
        rec.bank = bank;
        rec.offset = index * block;
        std::memcpy(rec.bytes, banks[static_cast<unsigned>(bank)] + rec.offset, block);
        if (bank == Bank::Ram)
            saved_ram[index] = 1;
    }
    void upload(Word dest) override {
        if (!probe || dest % chunk)
            return;
        const auto hint = probe(dest);
        if (hint && hint->length && !(hint->length % chunk) &&
            hint->length <= DcMemory::kVramSize - dest && hint->ram_offset < DcMemory::kRamSize &&
            hint->length <= DcMemory::kRamSize - hint->ram_offset)
            pending.push_back({dest, *hint});
    }

    void finish(Entry* save) {
        if (active != this)
            throw std::logic_error("no active rollback step");
        memory.set_history_ram_flags(nullptr);
        active = nullptr;
        for (const auto& rec : scratch) {
            const auto b = static_cast<unsigned>(rec.bank);
            auto* base = banks[b] + rec.offset;
            seen[b][rec.offset / block / 64] = 0;
            if (rec.bank == Bank::Ram)
                saved_ram[rec.offset / block] = 0;
            // A discarded preview and its undo cancel unless playback saw the preview.
            // Conversely, a committed step without an audio packet still changed ARAM.
            if (rec.bank == Bank::Aram && (save != nullptr) != audio_sampled)
                memory.invalidate_audio_page(rec.offset);
            if (!save) {
                std::memcpy(base, rec.bytes, block);
                // A runahead draw can consume the dirty bits before the preview is undone.
                if (rec.bank == Bank::Vram)
                    memory.mark_vram_dirty_range(rec.offset, rec.offset + block);
                continue;
            }
            for (Word n = 0; n < block; n += chunk) {
                const auto off = rec.offset + n;
                const auto* old = rec.bytes + n;
                if (!std::memcmp(old, base + n, chunk))
                    continue;
                if (rec.bank == Bank::Vram && !sources.empty()) {
                    const Word src = sources[off / chunk];
                    if (src != UINT32_MAX && !std::memcmp(old, banks[0] + src, chunk)) {
                        save->references.push_back({off, src});
                        continue;
                    }
                }
                auto& copy = save->raw.emplace_back();
                copy.bank = rec.bank;
                copy.offset = off;
                std::memcpy(copy.bytes, old, chunk);
            }
        }
        if (save) {
            for (auto [dest, src] : pending)
                for (Word i = 0; i < src.length; i += chunk)
                    sources[(dest + i) / chunk] = src.ram_offset + i;
        }
        pending.clear();
        scratch.clear();
    }
};

History::History(DcMemory& m, UploadProbe fn) : impl_(std::make_unique<Impl>(m, std::move(fn))) {}
History::~History() {
    if (Impl::active == impl_.get())
        impl_->finish(nullptr);
}

Ticket History::reset(int frame, Checkpoint::Image devices) {
    auto& h = *impl_;
    if (Impl::active || !devices)
        throw std::logic_error("invalid history boundary");
    h.entries.clear();
    h.memory.invalidate_audio_pages();
    h.entries.push_back({{++h.serial, frame}, Devices(devices, nullptr), {}, {}});
    return current();
}
void History::trim() {
    if (Impl::active || impl_->entries.empty())
        throw std::logic_error("invalid history trim");
    auto& entries = impl_->entries;
    while (entries.size() > 1) entries.pop_front();
    std::vector<Block<chunk>>().swap(entries.front().raw);
    std::vector<Reference>().swap(entries.front().references);
}
Ticket History::current() const {
    if (impl_->entries.empty())
        throw std::logic_error("no rollback baseline");
    return impl_->entries.back().ticket;
}
Ticket History::ticket_for_replay(int frame) const {
    for (const auto& entry : impl_->entries)
        if (entry.ticket.frame == frame)
            return entry.ticket;
    throw std::logic_error("replay target outside live history");
}

std::uint64_t History::fingerprint() const {
    const auto& h = *impl_;
    if (Impl::active || h.entries.empty())
        throw std::logic_error("cannot checksum an unfinished step");
    // Read four words in parallel. Neither the undo log nor the ticket, shared
    // page addresses, renderer cache, or input-reuse metadata enter the digest.
    using Words = std::array<std::uint64_t, 4>;
    constexpr std::uint64_t prime = 1099511628211ull;
    std::uint64_t hash = 14695981039346656037ull;
    auto append = [&](const Byte* data, std::size_t size) {
        Words lanes{};
        hash = (hash ^ size) * prime;
        while (size >= sizeof(Words)) {
            Words block;
            std::memcpy(block.data(), data, sizeof(block));
            for (unsigned i = 0; i < lanes.size(); ++i)
                lanes[i] = std::rotl((lanes[i] ^ block[i]) * prime, 27);
            data += sizeof(block);
            size -= sizeof(block);
        }
        for (auto lane : lanes) hash = std::rotl((hash ^ lane) * prime, 27);
        for (std::size_t i = 0; i < size; ++i) hash = (hash ^ data[i]) * prime;
    };
    for (const auto& bank : h.ranges) append(bank.base, bank.size);
    for (const auto& p : h.entries.back().devices.pages) append(p->data(), p->size());
    return hash;
}
void History::begin() {
    if (Impl::active || impl_->entries.empty())
        throw std::logic_error("invalid rollback step");
    impl_->audio_sampled = false;
    Impl::active = impl_.get();
    impl_->memory.set_history_ram_flags(impl_->saved_ram.data());
}
Ticket History::commit(Checkpoint::Image devices, const StepInfo& step) {
    auto& h = *impl_;
    if (Impl::active != &h || !devices)
        throw std::logic_error("invalid rollback commit");
    Entry next{{++h.serial, current().frame + 1},
               Devices(devices, &h.entries.back().devices),
               {},
               {},
               step};
    h.finish(&next);
    h.entries.push_back(std::move(next));
    if (h.entries.size() > depth + 1) {
        h.entries.pop_front();
        std::vector<Block<chunk>>().swap(h.entries.front().raw);
        std::vector<Reference>().swap(h.entries.front().references);
    }
    return current();
}
Checkpoint::Image History::discard() {
    impl_->finish(nullptr);
    return impl_->entries.back().devices.image();
}
Checkpoint::Image History::rewind(Ticket target) {
    auto& h = *impl_;
    const auto found = std::find_if(h.entries.begin(), h.entries.end(),
                                    [target](const Entry& e) { return e.ticket == target; });
    if (Impl::active || found == h.entries.end())
        throw std::logic_error("stale rollback handle");
    auto devices = found->devices.image();
    while (current() != target) {
        const auto& step = h.entries.back();
        // All references point into RAM at the END of this particular step.
        for (const auto& ref : step.references) {
            std::memcpy(h.banks[1] + ref.vram, h.banks[0] + ref.ram, chunk);
            h.memory.mark_vram_dirty_range(ref.vram, ref.vram + chunk);
        }
        for (const auto& r : step.raw) {
            if (r.bank == Bank::Aram)
                h.memory.invalidate_audio_page(r.offset);
            if (r.bank == Bank::Vram)
                h.memory.mark_vram_dirty_range(r.offset, r.offset + chunk);
            std::memcpy(h.banks[static_cast<unsigned>(r.bank)] + r.offset, r.bytes, chunk);
        }
        h.entries.pop_back();
    }
    return devices;
}
std::optional<ReusedStep> History::reuse(Ticket parent, Inputs corrected) {
    auto& h = *impl_;
    const auto found = std::find_if(h.entries.begin(), h.entries.end(),
                                    [parent](const Entry& e) { return e.ticket == parent; });
    if (Impl::active || found == h.entries.end())
        throw std::logic_error("stale rollback handle");
    auto child = found + 1;
    if (child == h.entries.end() ||
        std::any_of(child, h.entries.end(),
                    [](const Entry& e) {
                        return !e.step.buttons[0] || e.step.output.load != Load::None;
                    }) ||
        !child->devices.correct_buttons(child->step, corrected))
        return std::nullopt;

    // The first step's RAM undo data and unconfirmed audio are still exact.
    // Undo only later steps, and invalidate tickets to the abandoned child.
    child->step.keys = corrected;
    child->ticket.serial = ++h.serial;
    const auto output = child->step.output;
    return ReusedStep{rewind(child->ticket), output};
}
Checkpoint::Image History::abandon_after(int confirmed) {
    for (const auto& step : impl_->entries)
        if (step.ticket.frame == confirmed)
            return rewind(step.ticket);
    throw std::logic_error("confirmed state no longer retained");
}
std::size_t History::references() const {
    std::size_t count = 0;
    for (const auto& step : impl_->entries) count += step.references.size();
    return count;
}
std::size_t History::retained_bytes() const {
    std::size_t n = 0;
    const Devices* prev = nullptr;
    for (const auto& step : impl_->entries) {
        n += step.raw.capacity() * sizeof(Block<chunk>) +
             step.references.capacity() * sizeof(Reference);
        const auto& pages = step.devices.pages;
        for (std::size_t i = 0; i < pages.size(); ++i)
            if (!prev || i >= prev->pages.size() || prev->pages[i] != pages[i])
                n += pages[i]->size();
        prev = &step.devices;
    }
    return n;
}

}  // namespace dream::netplay
