#include "dream/render/sprite_atlas.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>

#include "dream/render/tsp.h"

namespace dream::render {
namespace {

constexpr unsigned kTile = SpriteAtlas::kTile;
constexpr unsigned kColumns = SpriteAtlas::kSide / kTile;
constexpr unsigned kCapacity = kColumns * kColumns;
constexpr std::size_t kParallelDecodeThreshold = 64;
constexpr unsigned kMaxWorkerThreads = 4;

// For twiddled Palette4 the low Morton bit is Y. Each byte encodes two
// vertically adjacent texels. The byte offsets are the same for every tile.
void decode_tile(const std::uint8_t* source, const std::uint32_t* colours,
                 std::span<std::uint32_t, kTile * kTile> pixels) {
    static const auto offsets = [] {
        std::array<std::uint8_t, kTile * kTile / 2> table{};
        for (unsigned y = 0; y < kTile; y += 2)
            for (unsigned x = 0; x < kTile; ++x)
                table[y / 2 * kTile + x] =
                    static_cast<std::uint8_t>(twiddle_index(x, y, kTile, kTile) / 2);
        return table;
    }();
    for (unsigned y = 0; y < kTile; y += 2)
        for (unsigned x = 0; x < kTile; ++x) {
            const auto pair = source[offsets[y / 2 * kTile + x]];
            pixels[y * kTile + x] = colours[pair & 15u];
            pixels[(y + 1) * kTile + x] = colours[pair >> 4];
        }
}

void write_slot_pixels(std::vector<std::uint32_t>& page, std::size_t slot,
                       std::span<const std::uint32_t, kTile * kTile> pixels) {
    const auto x = static_cast<unsigned>(slot % kColumns) * kTile;
    const auto y = static_cast<unsigned>(slot / kColumns) * kTile;
    auto* dest = page.data() + y * SpriteAtlas::kSide + x;
    for (unsigned row = 0; row < kTile; ++row)
        std::copy_n(pixels.data() + row * kTile, kTile, dest + row * SpriteAtlas::kSide);
}

void copy_slot_pixels(const std::vector<std::uint32_t>& src_page, std::size_t src_slot,
                      std::vector<std::uint32_t>& dst_page, std::size_t dst_slot) {
    const auto sx = static_cast<unsigned>(src_slot % kColumns) * kTile;
    const auto sy = static_cast<unsigned>(src_slot / kColumns) * kTile;
    const auto dx = static_cast<unsigned>(dst_slot % kColumns) * kTile;
    const auto dy = static_cast<unsigned>(dst_slot / kColumns) * kTile;
    const auto* src = src_page.data() + sy * SpriteAtlas::kSide + sx;
    auto* dst = dst_page.data() + dy * SpriteAtlas::kSide + dx;
    for (unsigned row = 0; row < kTile; ++row)
        std::copy_n(src + row * SpriteAtlas::kSide, kTile, dst + row * SpriteAtlas::kSide);
}

}  // namespace

struct SpriteAtlas::WorkerPool {
    using JobFn = std::function<void(std::size_t, std::size_t)>;

    explicit WorkerPool(unsigned thread_count) {
        threads_.reserve(thread_count);
        for (unsigned i = 0; i < thread_count; ++i)
            threads_.emplace_back([this, i] { run(i + 1); });
    }

    ~WorkerPool() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
            ++generation_;
        }
        work_cv_.notify_all();
    }

    unsigned worker_count() const noexcept { return static_cast<unsigned>(threads_.size()); }

    void run_parallel(std::size_t count, const JobFn& fn) {
        const std::size_t parts = threads_.size() + 1;
        const std::size_t chunk = (count + parts - 1) / parts;
        {
            std::lock_guard lock(mutex_);
            job_ = &fn;
            total_ = count;
            chunk_ = chunk;
            remaining_ = threads_.size();
            ++generation_;
        }
        work_cv_.notify_all();
        const std::size_t end0 = std::min(chunk, count);
        if (end0 > 0)
            fn(0, end0);
        std::unique_lock lock(mutex_);
        done_cv_.wait(lock, [this] { return remaining_ == 0; });
        job_ = nullptr;
    }

private:
    void run(std::size_t index) {
        std::uint64_t seen = 0;
        while (true) {
            const JobFn* fn = nullptr;
            std::size_t begin = 0, end = 0;
            {
                std::unique_lock lock(mutex_);
                work_cv_.wait(lock, [&] { return generation_ != seen; });
                seen = generation_;
                if (stop_)
                    return;
                fn = job_;
                begin = std::min(index * chunk_, total_);
                end = std::min(begin + chunk_, total_);
            }
            if (fn && begin < end)
                (*fn)(begin, end);
            {
                std::lock_guard lock(mutex_);
                if (--remaining_ == 0)
                    done_cv_.notify_one();
            }
        }
    }

    std::mutex mutex_;
    std::condition_variable work_cv_, done_cv_;
    const JobFn* job_ = nullptr;
    std::size_t total_ = 0, chunk_ = 0, remaining_ = 0;
    std::uint64_t generation_ = 0;
    bool stop_ = false;
    std::vector<std::jthread> threads_;
};

SpriteAtlas::SpriteAtlas() = default;
SpriteAtlas::~SpriteAtlas() = default;
SpriteAtlas::SpriteAtlas(SpriteAtlas&&) noexcept = default;
SpriteAtlas& SpriteAtlas::operator=(SpriteAtlas&&) noexcept = default;

void SpriteAtlas::prepare(const Frame& frame, std::span<const std::uint8_t> vram,
                          std::span<const std::uint32_t, 1024> palette,
                          const TextureTransform& transform,
                          const std::function<bool(const Polygon&)>& skip) {
    entries_.clear();
    page_count_ = 0;
    for (const auto& list : frame.lists)
        for (const auto& p : list) {
            if (!(p.pcw & 8u) || (skip && skip(p)))
                continue;
            auto& entry = entries_[key(p)];
            entry.tcw = p.tcw;
            entry.tsp = p.tsp;
            entry.filtered = entry.filtered || tsp_filter_mode(p.tsp) != 0;
            // Even one repeating use needs a standalone texture with hardware wrap.
            entry.tiled = entry.tiled || polygon_tiles(frame, p);
        }

    std::fill(page_dirty_.begin(), page_dirty_.end(), 0);
    for (auto& slot : slots_) slot.used_this_frame = false;

    struct PackedItem {
        Entry* entry;
        std::size_t slot;
    };
    struct DecodeJob {
        Entry* entry;
        std::size_t slot;
    };
    std::vector<PackedItem> packed;
    std::vector<Entry*> to_allocate;
    std::vector<DecodeJob> to_decode;

    if (!have_palette_ ||
        std::memcmp(last_palette_.data(), palette.data(), sizeof last_palette_) != 0) {
        std::copy(palette.begin(), palette.end(), last_palette_.begin());
        compute_palette_hashes(palette, palette_hashes_);
        have_palette_ = true;
    }

    for (auto& [id, entry] : entries_) {
        auto& info = entry.info;
        entry.valid = describe_texture(entry.tcw, entry.tsp, frame.texture_stride, info);
        entry.needs_transform = entry.valid && transform.matches(info);
        if (!entry.valid || entry.tiled || info.width != kTile || info.height != kTile ||
            info.format != PixelFormat::Palette4 || !info.twiddled || info.vq || info.mipmapped ||
            static_cast<std::size_t>(info.address) + (kTile * kTile) / 2 > vram.size())
            continue;

        entry.hash = texture_content_hash(info, vram.data(), vram.size(), palette_hashes_);
        const auto slot_key = entry.cache_key();
        if (const auto it = key_to_slot_.find(slot_key); it != key_to_slot_.end()) {
            const std::size_t slot = it->second;
            auto& state = slots_[slot];
            state.used_this_frame = true;
            const bool reuse =
                !entry.needs_transform && state.hash == entry.hash && !state.transformed;
            if (!reuse) {
                state.hash = entry.hash;
                state.transformed = entry.needs_transform;
                page_dirty_[slot / kCapacity] = 1;
                to_decode.push_back({&entry, slot});
            }
            packed.push_back({&entry, slot});
        } else {
            to_allocate.push_back(&entry);
        }
    }

    // Double-buffered sprite lists can move a whole set of tiles to new VRAM
    // addresses. Rebind unused slots with the same texels and palette bank before
    // reclaiming them. A patch can depend on the address even for identical bytes.
    if (!to_allocate.empty() && packed.size() < key_to_slot_.size()) {
        std::unordered_multimap<std::uint64_t, std::size_t> reusable;
        for (std::size_t i = 0; i < slots_.size(); ++i) {
            const auto& slot = slots_[i];
            if (slot.occupied && !slot.used_this_frame && !slot.transformed)
                reusable.emplace(slot.hash, i);
        }
        std::erase_if(to_allocate, [&](Entry* entry) {
            if (entry->needs_transform)
                return false;
            const auto it = reusable.find(entry->hash);
            if (it == reusable.end())
                return false;
            const auto index = it->second;
            reusable.erase(it);
            auto& slot = slots_[index];
            key_to_slot_.erase(slot.key);
            slot.key = entry->cache_key();
            slot.used_this_frame = true;
            key_to_slot_[slot.key] = index;
            packed.push_back({entry, index});
            return true;
        });
    }

    // Reclaim slots no longer referenced in this frame before allocating fresh slots/pages.
    for (std::size_t s = 0; s < slots_.size(); ++s) {
        if (slots_[s].occupied && !slots_[s].used_this_frame) {
            key_to_slot_.erase(slots_[s].key);
            slots_[s].occupied = false;
            free_slots_.push_back(s);
            std::push_heap(free_slots_.begin(), free_slots_.end(), std::greater<>{});
        }
    }

    if (packed.empty() && to_allocate.empty()) {
        slots_.clear();
        key_to_slot_.clear();
        free_slots_.clear();
        return;
    }

    const auto ensure_page_for = [&](std::size_t slot) {
        const std::size_t page = slot / kCapacity;
        while (page >= pages_.size()) {
            pages_.emplace_back(kSide * kSide);
            page_dirty_.push_back(1);
        }
    };

    for (Entry* entry : to_allocate) {
        std::size_t slot = 0;
        if (!free_slots_.empty()) {
            std::pop_heap(free_slots_.begin(), free_slots_.end(), std::greater<>{});
            slot = free_slots_.back();
            free_slots_.pop_back();
        } else {
            slot = slots_.size();
            slots_.emplace_back();
        }
        ensure_page_for(slot);
        const auto slot_key = entry->cache_key();
        slots_[slot] = {slot_key, entry->hash, entry->needs_transform, true, true};
        key_to_slot_[slot_key] = slot;
        page_dirty_[slot / kCapacity] = 1;
        packed.push_back({entry, slot});
        to_decode.push_back({entry, slot});
    }

    // Batch pure-CPU decoding into disjoint atlas slots. GPU uploads stay single-threaded.
    if (!to_decode.empty()) {
        // Patch callbacks run only on the video thread. A selector that excludes
        // all dirty atlas tiles keeps parallel decoding available.
        const bool parallel = to_decode.size() >= kParallelDecodeThreshold &&
                              std::none_of(to_decode.begin(), to_decode.end(), [](const auto& job) {
                                  return job.entry->needs_transform;
                              });
        if (parallel) {
            if (!workers_) {
                const unsigned hw = std::thread::hardware_concurrency();
                const unsigned count = std::min(hw > 1 ? hw - 1 : 0u, kMaxWorkerThreads);
                if (count > 0)
                    workers_ = std::make_unique<WorkerPool>(count);
            }
        }
        const auto run_range = [&](std::size_t begin, std::size_t end) {
            std::array<std::uint32_t, kTile * kTile> pixels;
            for (std::size_t i = begin; i < end; ++i) {
                const auto& job = to_decode[i];
                const auto& info = job.entry->info;
                decode_tile(vram.data() + info.address, palette.data() + info.palette_base, pixels);
                if (job.entry->needs_transform)
                    transform.apply(info, job.entry->hash, pixels);
                write_slot_pixels(pages_[job.slot / kCapacity], job.slot % kCapacity, pixels);
            }
        };
        if (parallel && workers_ && workers_->worker_count() > 0)
            workers_->run_parallel(to_decode.size(), run_range);
        else
            run_range(0, to_decode.size());
    }

    // Compact only when active tiles fit into fewer pages so steady-state frames never shift
    // existing slots on surviving pages.
    const std::size_t target_pages = (packed.size() + kCapacity - 1) / kCapacity;
    const std::size_t limit = target_pages * kCapacity;
    if (slots_.size() > limit) {
        for (auto& item : packed) {
            if (item.slot < limit)
                continue;
            std::pop_heap(free_slots_.begin(), free_slots_.end(), std::greater<>{});
            const std::size_t dst = free_slots_.back();
            free_slots_.pop_back();
            ensure_page_for(dst);
            copy_slot_pixels(pages_[item.slot / kCapacity], item.slot % kCapacity,
                             pages_[dst / kCapacity], dst % kCapacity);
            slots_[dst] = slots_[item.slot];
            slots_[item.slot].occupied = false;
            slots_[item.slot].used_this_frame = false;
            key_to_slot_[slots_[dst].key] = dst;
            page_dirty_[dst / kCapacity] = 1;
            item.slot = dst;
        }
        slots_.resize(limit);
        std::erase_if(free_slots_, [limit](std::size_t s) { return s >= limit; });
        std::make_heap(free_slots_.begin(), free_slots_.end(), std::greater<>{});
    }

    for (const auto& item : packed) {
        const auto slot = static_cast<unsigned>(item.slot % kCapacity);
        item.entry->page = item.slot / kCapacity;
        const auto x = slot % kColumns * kTile;
        const auto y = slot / kColumns * kTile;
        item.entry->tile = {static_cast<float>(x), static_cast<float>(y), 1.0f / kSide, kTile};
    }
    page_count_ = target_pages;
}

}  // namespace dream::render
