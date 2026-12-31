// See texture_cache.h.
#include "dream/render/vk/texture_cache.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_set>
#include <utility>

#include "dream/render/tsp.h"

#include "sprite_linear_softening_comp.h"
#include "sprite_xbrz_comp.h"

namespace dream::render::vk {

namespace {

constexpr std::uint32_t kMaxTextures = 8192;
constexpr std::size_t kEvictThreshold = kMaxTextures * 3 / 4;
constexpr std::uint64_t kEvictGraceFrames = 120;
constexpr std::size_t kMaxRoutineEvictions = 8;

// Keys whose backing VRAM or palette bank changed since they were last uploaded.
// Marked dirty in invalidate_range() / set_palette() and updated in-place via
// vkCmdCopyBufferToImage on next use, avoiding per-frame vkDeviceWaitIdle +
// vkAllocateMemory + vkCreateImage churn.
std::unordered_set<std::uint64_t> g_dirty_keys;
std::vector<std::uint32_t> g_decode_scratch;
std::vector<std::uint16_t> g_16bit_scratch;
std::vector<std::uint8_t> g_index_scratch;

// Shared linear staging buffer pool for all texture uploads: replaces per-texture HostBuffers
// (which previously created a separate vkAllocateMemory + vkMapMemory per texture). Reset once
// per frame in begin_frame() after Offscreen's fence confirms the previous frame's copies are
// complete.
class StagingPool {
public:
    // Keep one small upload buffer hot. Large atlas uploads stay contiguous.
    static constexpr VkDeviceSize kChunkSize = 1ull << 20;
    static constexpr unsigned kWindow = 120;
    static constexpr VkDeviceSize kAlign = 256;

    void reset_frame() noexcept {
        // This slot's fence has retired. Keep the high water mark from two
        // adjacent windows so bursts near a window boundary still reuse buffers.
        if (!chunks_.empty()) {
            window_used_ = std::max(window_used_, chunk_idx_ + (offset_ != 0));
            if (++frames_ == kWindow) {
                const auto keep = std::max({std::size_t{1}, prior_used_, window_used_});
                while (chunks_.size() > keep) {
                    reserved_ -= chunks_.back().capacity();
                    chunks_.pop_back();
                }
                prior_used_ = std::exchange(window_used_, 0);
                frames_ = 0;
            }
        }
        chunk_idx_ = 0;
        offset_ = 0;
    }

    bool alloc(const Context& ctx, VkDeviceSize bytes, VkBuffer& out_buf, VkDeviceSize& out_off,
               void*& out_ptr) {
        if (bytes == 0)
            return false;
        const VkDeviceSize aligned_bytes = (bytes + kAlign - 1) & ~(kAlign - 1);
        while (chunk_idx_ < chunks_.size()) {
            HostBuffer& c = chunks_[chunk_idx_];
            const VkDeviceSize off = (offset_ + kAlign - 1) & ~(kAlign - 1);
            if (off + aligned_bytes <= c.capacity()) {
                out_buf = c.handle();
                out_off = off;
                out_ptr = static_cast<char*>(c.mapped()) + off;
                offset_ = off + aligned_bytes;
                return true;
            }
            ++chunk_idx_;
            offset_ = 0;
        }
        const VkDeviceSize cap = std::max(kChunkSize, aligned_bytes);
        HostBuffer fresh;
        if (!fresh.ensure(ctx, cap,
                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))
            return false;
        chunks_.push_back(std::move(fresh));
        HostBuffer& c = chunks_.back();
        reserved_ += c.capacity();
        peak_ = std::max(peak_, reserved_);
        chunk_idx_ = chunks_.size() - 1;
        out_buf = c.handle();
        out_off = 0;
        out_ptr = c.mapped();
        offset_ = aligned_bytes;
        return true;
    }

    VkDeviceSize reserved() const noexcept { return reserved_; }
    VkDeviceSize peak() const noexcept { return peak_; }

    void destroy() {
        chunks_.clear();
        window_used_ = prior_used_ = frames_ = 0;
        reserved_ = peak_ = 0;
        chunk_idx_ = 0;
        offset_ = 0;
    }

private:
    std::vector<HostBuffer> chunks_;
    std::size_t chunk_idx_ = 0, window_used_ = 0, prior_used_ = 0;
    unsigned frames_ = 0;
    VkDeviceSize reserved_ = 0, peak_ = 0;
    VkDeviceSize offset_ = 0;
};

// Device-local memory slab sub-allocator for cached VkImages: collapses thousands of individual
// vkAllocateMemory() calls (which hit Windows WDDM's 4096-allocation ceiling and cause stage-load
// stutters) into a handful of 16 MB slabs.
class VramSlabPool {
public:
    static constexpr VkDeviceSize kSlabSize = 16ull * 1024 * 1024;  // 16 MB per slab

    struct Allocation {
        std::size_t slab = ~std::size_t{0};
        VkDeviceSize offset = 0;
        VkDeviceSize size = 0;
    };

    bool alloc(const Context& ctx, const VkMemoryRequirements& req, VkDeviceMemory& out_mem,
               VkDeviceSize& out_off, Allocation* out_alloc = nullptr) {
        const std::uint32_t type = find_memory_type(ctx.physical_device(), req.memoryTypeBits,
                                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type == UINT32_MAX)
            return false;
        const VkDeviceSize align = std::max<VkDeviceSize>(1, req.alignment);
        for (std::size_t i = 0; i < slabs_.size(); ++i) {
            Slab& s = slabs_[i];
            if (s.memory_type != type)
                continue;
            for (std::size_t b = 0; b < s.free_blocks.size(); ++b) {
                const auto [b_off, b_size] = s.free_blocks[b];
                const VkDeviceSize off = (b_off + align - 1) & ~(align - 1);
                if (off + req.size <= b_off + b_size) {
                    const VkDeviceSize prefix = off - b_off;
                    const VkDeviceSize tail_off = off + req.size;
                    const VkDeviceSize tail_size = (b_off + b_size) - tail_off;
                    if (prefix > 0 && tail_size > 0) {
                        s.free_blocks[b] = {b_off, prefix};
                        s.free_blocks.insert(
                            s.free_blocks.begin() + static_cast<std::ptrdiff_t>(b + 1),
                            {tail_off, tail_size});
                    } else if (prefix > 0) {
                        s.free_blocks[b] = {b_off, prefix};
                    } else if (tail_size > 0) {
                        s.free_blocks[b] = {tail_off, tail_size};
                    } else {
                        s.free_blocks.erase(s.free_blocks.begin() + static_cast<std::ptrdiff_t>(b));
                    }
                    out_mem = s.memory;
                    out_off = off;
                    if (out_alloc)
                        *out_alloc = {i, off, req.size};
                    return true;
                }
            }
            const VkDeviceSize off = (s.offset + align - 1) & ~(align - 1);
            if (off + req.size <= s.size) {
                s.offset = off + req.size;
                out_mem = s.memory;
                out_off = off;
                if (out_alloc)
                    *out_alloc = {i, off, req.size};
                return true;
            }
        }
        const VkDeviceSize alloc_size = std::max(kSlabSize, req.size);
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = alloc_size;
        mai.memoryTypeIndex = type;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        if (vkAllocateMemory(ctx.device(), &mai, nullptr, &mem) != VK_SUCCESS)
            return false;
        slabs_.push_back({mem, type, alloc_size, req.size, {}});
        out_mem = mem;
        out_off = 0;
        if (out_alloc)
            *out_alloc = {slabs_.size() - 1, 0, req.size};
        return true;
    }

    void free(const Allocation& a) noexcept {
        if (a.slab >= slabs_.size() || a.size == 0)
            return;
        Slab& s = slabs_[a.slab];
        auto& blocks = s.free_blocks;
        auto it =
            std::lower_bound(blocks.begin(), blocks.end(), a.offset,
                             [](const auto& block, VkDeviceSize off) { return block.first < off; });
        it = blocks.insert(it, {a.offset, a.size});
        if (it != blocks.begin()) {
            auto prev = it - 1;
            if (prev->first + prev->second == it->first) {
                prev->second += it->second;
                it = blocks.erase(it) - 1;
            }
        }
        if (it + 1 != blocks.end() && it->first + it->second == (it + 1)->first) {
            it->second += (it + 1)->second;
            blocks.erase(it + 1);
        }
        while (!blocks.empty() && blocks.back().first + blocks.back().second == s.offset) {
            s.offset = blocks.back().first;
            blocks.pop_back();
        }
    }

    // Reclaims all sub-allocations after every cached VkImage has been destroyed (invalidate()).
    void reset_offsets() noexcept {
        for (Slab& s : slabs_) {
            s.offset = 0;
            s.free_blocks.clear();
        }
    }

    void destroy(VkDevice dev) {
        if (dev) {
            for (Slab& s : slabs_) {
                if (s.memory)
                    vkFreeMemory(dev, s.memory, nullptr);
            }
        }
        slabs_.clear();
    }

private:
    struct Slab {
        VkDeviceMemory memory = VK_NULL_HANDLE;
        std::uint32_t memory_type = UINT32_MAX;
        VkDeviceSize size = 0;
        VkDeviceSize offset = 0;
        std::vector<std::pair<VkDeviceSize, VkDeviceSize>> free_blocks;
    };
    std::vector<Slab> slabs_;
};

std::array<StagingPool, TextureCache::kFramesInFlight> g_staging_pools;
VramSlabPool g_vram_pool;
VramSlabPool g_sprite_pool;

// Repeat and mirror only describe what happens outside the unit square. A polygon that never goes
// there cannot tell them apart from clamping at the guest's own resolution, and above it clamping
// is the only one that does not fetch the far edge of the texture for the outermost half-texel.
VkSamplerAddressMode address_mode(bool clamp, bool flip, bool tiled) {
    if (clamp || !tiled)
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    return flip ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT : VK_SAMPLER_ADDRESS_MODE_REPEAT;
}

}  // namespace

TextureCache::~TextureCache() {
    destroy();
}

bool TextureCache::create(Context& ctx, VkDescriptorSetLayout layout) {
    ctx_ = &ctx;
    layout_ = layout;
    VkDescriptorPoolSize size{};
    size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    // The white fallback, the compute filter, and per-sampler descriptor variants share this pool.
    size.descriptorCount = kMaxTextures * 2 + kMaxSpriteImages + 1;
    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = size.descriptorCount;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &size;
    dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    if (vkCreateDescriptorPool(ctx.device(), &dpci, nullptr, &pool_) != VK_SUCCESS) {
        error_ = "vkCreateDescriptorPool failed";
        return false;
    }
    palette_entry_.info = TextureInfo{};
    palette_entry_.info.width = 1024;
    palette_entry_.info.height = 1;
    palette_entry_.sampler = sampler_for(0, false);
    if (!palette_entry_.sampler ||
        !create_image(palette_entry_, VK_IMAGE_USAGE_TRANSFER_DST_BIT, false)) {
        error_ = "failed to create the GPU palette texture";
        return false;
    }
    palette_dirty_ = true;
    // Use a core packed format plus view swizzle for ARGB4444. If the device
    // lacks any required feature, keep the existing RGBA8 fallback.
    constexpr std::array<VkFormat, 3> kNative16Candidates{
        VK_FORMAT_A1R5G5B5_UNORM_PACK16,
        VK_FORMAT_R5G6B5_UNORM_PACK16,
        VK_FORMAT_R4G4B4A4_UNORM_PACK16,
    };
    constexpr VkFormatFeatureFlags kNative16Required =
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    native16_formats_.fill(VK_FORMAT_UNDEFINED);
    for (std::size_t i = 0; i < kNative16Candidates.size(); ++i) {
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(ctx.physical_device(), kNative16Candidates[i], &fp);
        if ((fp.optimalTilingFeatures & kNative16Required) == kNative16Required)
            native16_formats_[i] = kNative16Candidates[i];
    }
    return true;
}

void TextureCache::set_memory(const std::uint8_t* vram, std::size_t vram_size,
                              const std::uint32_t* palette_ram, PaletteFormat palette_format) {
    vram_ = vram;
    vram_size_ = vram_size;
    if (palette_ram)
        unpack_palette(palette_ram, palette_format, palette_);
    palette_dirty_ = true;
    invalidate();
}

void TextureCache::set_texture_transform(TextureTransform transform) {
    if (!entries_.empty())
        invalidate();
    texture_transform_ = std::move(transform);
}

void TextureCache::begin_frame(std::size_t slot) noexcept {
    frame_slot_ = slot % kFramesInFlight;
    g_staging_pools[frame_slot_].reset_frame();
    if (sprite_pools_[frame_slot_])
        vkResetDescriptorPool(ctx_->device(), sprite_pools_[frame_slot_], 0);
    sprite_reset_after_limit_ = sprite_cache_full_;
    if (sprite_reset_after_limit_) {
        vkDeviceWaitIdle(ctx_->device());
        clear_scaled_sprites();
    }
    sprite_start_bytes_ = scaled_sprite_bytes_;
    sprite_start_dispatches_ = sprite_dispatches;
}

void TextureCache::invalidate() {
    if (!ctx_ || !ctx_->device())
        return;
    vkDeviceWaitIdle(ctx_->device());
    clear_guest_textures();
    clear_scaled_sprites();
}

void TextureCache::clear_guest_textures() {
    pending_uploads_.clear();
    for (auto& page : atlas_pages_) free_entry(page);
    atlas_pages_.clear();
    for (auto& [key, e] : entries_) free_entry(e);
    entries_.clear();
    g_dirty_keys.clear();
    g_vram_pool.reset_offsets();
}

void TextureCache::evict_textures(std::size_t target, bool allow_wait) {
    if (!ctx_ || !ctx_->device() || entries_.empty() || target == 0)
        return;
    const auto erase_key = [&](std::uint64_t key) {
        if (auto it = entries_.find(key); it != entries_.end()) {
            g_dirty_keys.erase(key);
            free_entry(it->second);
            entries_.erase(it);
        }
    };
    if (!allow_wait) {
        std::vector<std::uint64_t> stale;
        stale.reserve(target);
        const bool over_threshold = entries_.size() > kEvictThreshold;
        for (const auto& [key, e] : entries_) {
            if (frame_index_ >= e.last_used_frame + kEvictGraceFrames &&
                (over_threshold || g_dirty_keys.contains(key))) {
                stale.push_back(key);
                if (stale.size() >= target)
                    break;
            }
        }
        for (const auto key : stale) erase_key(key);
        return;
    }
    std::vector<std::pair<std::uint64_t, std::uint64_t>> candidates;
    candidates.reserve(entries_.size());
    for (const auto& [key, e] : entries_) {
        if (frame_index_ > e.last_used_frame + kFramesInFlight)
            candidates.emplace_back(e.last_used_frame, key);
    }
    if (candidates.size() < target) {
        candidates.clear();
        for (const auto& [key, e] : entries_) {
            if (e.last_used_frame < frame_index_)
                candidates.emplace_back(e.last_used_frame, key);
        }
        if (candidates.empty())
            return;
        vkDeviceWaitIdle(ctx_->device());
    }
    if (candidates.size() > target) {
        std::nth_element(candidates.begin(),
                         candidates.begin() + static_cast<std::ptrdiff_t>(target),
                         candidates.end());
        candidates.resize(target);
    }
    for (const auto& [used, key] : candidates) {
        (void)used;
        erase_key(key);
    }
}

void TextureCache::free_entry(Entry& e) {
    for (auto& [key, set] : e.sampler_sets) {
        (void)key;
        if (set)
            vkFreeDescriptorSets(ctx_->device(), pool_, 1, &set);
    }
    e.sampler_sets.clear();
    if (e.set)
        vkFreeDescriptorSets(ctx_->device(), pool_, 1, &e.set);
    if (e.view)
        vkDestroyImageView(ctx_->device(), e.view, nullptr);
    if (e.image)
        vkDestroyImage(ctx_->device(), e.image, nullptr);
    if (e.memory)
        vkFreeMemory(ctx_->device(), e.memory, nullptr);
    if (e.slab_size > 0) {
        g_vram_pool.free({e.slab_index, e.slab_offset, e.slab_size});
        e.slab_index = ~std::size_t{0};
        e.slab_offset = 0;
        e.slab_size = 0;
    }
    e.staging.destroy();
}

bool TextureCache::set_palette(const std::uint32_t* palette_ram, PaletteFormat format) {
    if (!palette_ram)
        return false;
    std::uint32_t unpacked[1024]{};
    unpack_palette(palette_ram, format, unpacked);
    std::uint64_t changed_banks = 0;
    for (unsigned bank = 0; bank < 64; ++bank) {
        if (std::memcmp(unpacked + bank * 16, palette_ + bank * 16, 16 * sizeof(std::uint32_t)) !=
            0) {
            changed_banks |= (1ull << bank);
        }
    }
    if (changed_banks == 0)
        return false;
    std::memcpy(palette_, unpacked, sizeof palette_);
    palette_dirty_ = true;
    // GPU-palette entries sample palette_entry_ directly, so only CPU-decoded indexed entries
    // whose palette window actually changed need to be re-decoded and re-uploaded.
    for (const auto& [key, e] : entries_) {
        if (e.gpu_palette)
            continue;
        if (e.info.format == PixelFormat::Palette4) {
            const unsigned bank = e.info.palette_base >> 4;
            if (bank < 64 && (changed_banks & (1ull << bank)) != 0)
                g_dirty_keys.insert(key);
        } else if (e.info.format == PixelFormat::Palette8) {
            const unsigned base_bank = e.info.palette_base >> 4;
            if (base_bank <= 48 && (changed_banks & (0xFFFFull << base_bank)) != 0)
                g_dirty_keys.insert(key);
        }
    }
    return true;
}

std::size_t TextureCache::invalidate_range(std::uint32_t begin, std::uint32_t end) {
    if (!ctx_ || !ctx_->device() || end <= begin)
        return 0;
    std::size_t count = 0;
    for (const auto& [key, e] : entries_) {
        const std::uint32_t lo = e.info.address;
        const std::uint32_t bytes = e.info.size_bytes();
        // An entry the decoder rejected has no pixels and no size; it is kept so the failure is
        // not retried every frame, and a write cannot make it stale.
        if (bytes == 0)
            continue;
        if (lo < end && begin < lo + bytes) {
            g_dirty_keys.insert(key);
            ++count;
        }
    }
    overwritten += static_cast<std::uint32_t>(count);
    return count;
}

VkSampler TextureCache::sampler_for(std::uint32_t tsp, bool tiled) {
    const std::uint32_t key = tsp_sampler_key(tsp) | (tiled ? 0x40u : 0u);
    if (auto it = samplers_.find(key); it != samplers_.end())
        return it->second;

    // Filter mode 0 is point sampling; anything else is bilinear (the hardware's trilinear modes
    // need mipmaps, which are decoded but not yet uploaded as a chain).
    const bool bilinear = tsp_filter_mode(tsp) != 0;
    VkSamplerCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter = bilinear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.minFilter = sci.magFilter;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = address_mode(tsp_clamp_u(tsp) != 0, tsp_flip_u(tsp) != 0, tiled);
    sci.addressModeV = address_mode(tsp_clamp_v(tsp) != 0, tsp_flip_v(tsp) != 0, tiled);
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    sci.maxLod = VK_LOD_CLAMP_NONE;
    VkSampler sampler = VK_NULL_HANDLE;
    vkCreateSampler(ctx_->device(), &sci, nullptr, &sampler);
    samplers_.emplace(key, sampler);
    return sampler;
}

bool TextureCache::create_image(Entry& e, VkImageUsageFlags usage, bool sprite, VkFormat format) {
    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {e.info.width, e.info.height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(ctx_->device(), &ici, nullptr, &e.image) != VK_SUCCESS)
        return false;

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(ctx_->device(), e.image, &req);
    if (&e == &fallback_ || &e == &palette_entry_) {
        // Persistent images survive invalidate(), so keep them outside the slab pool.
        const std::uint32_t type = find_memory_type(ctx_->physical_device(), req.memoryTypeBits,
                                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type == UINT32_MAX)
            return false;
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        if (vkAllocateMemory(ctx_->device(), &mai, nullptr, &e.memory) != VK_SUCCESS)
            return false;
        if (vkBindImageMemory(ctx_->device(), e.image, e.memory, 0) != VK_SUCCESS)
            return false;
    } else {
        VkDeviceMemory slab_mem = VK_NULL_HANDLE;
        VkDeviceSize slab_off = 0;
        VramSlabPool::Allocation alloc{};
        if (!(sprite ? g_sprite_pool : g_vram_pool).alloc(*ctx_, req, slab_mem, slab_off, &alloc))
            return false;
        if (!sprite) {
            e.slab_index = alloc.slab;
            e.slab_offset = alloc.offset;
            e.slab_size = alloc.size;
        }
        if (vkBindImageMemory(ctx_->device(), e.image, slab_mem, slab_off) != VK_SUCCESS)
            return false;
    }

    VkImageViewCreateInfo vci{};
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = e.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    if (format == VK_FORMAT_R4G4B4A4_UNORM_PACK16) {
        // The guest word from high to low is A,R,G,B. The packed format
        // reads those nibbles as R,G,B,A. Remap only at the sampled view.
        vci.components = {VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A,
                          VK_COMPONENT_SWIZZLE_R};
    }
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(ctx_->device(), &vci, nullptr, &e.view) != VK_SUCCESS)
        return false;
    return true;
}
bool TextureCache::upload_raw(Entry& e, std::span<const std::uint8_t> data, VkFormat format) {
    const VkDeviceSize bytes = data.size();
    VkBuffer staging_buf = VK_NULL_HANDLE;
    VkDeviceSize staging_off = 0;
    void* staging_ptr = nullptr;
    if (!g_staging_pools[frame_slot_].alloc(*ctx_, bytes, staging_buf, staging_off, staging_ptr))
        return false;
    std::memcpy(staging_ptr, data.data(), static_cast<std::size_t>(bytes));

    if (e.image) {
        pending_uploads_.push_back(
            {e.image, staging_buf, staging_off, e.info.width, e.info.height, !e.image_initialized});
        e.image_initialized = true;
        return true;
    }
    if (!create_image(e, VK_IMAGE_USAGE_TRANSFER_DST_BIT, false, format)) {
        // A partially constructed image must never take the re-upload path on retry.
        free_entry(e);
        e = {};
        return false;
    }
    e.image_initialized = true;
    pending_uploads_.push_back(
        {e.image, staging_buf, staging_off, e.info.width, e.info.height, true});
    return true;
}

bool TextureCache::upload(Entry& e, std::span<const std::uint32_t> pixels) {
    return upload_raw(e,
                      {reinterpret_cast<const std::uint8_t*>(pixels.data()), pixels.size_bytes()},
                      VK_FORMAT_R8G8B8A8_UNORM);
}

void TextureCache::flush_uploads(VkCommandBuffer cmd) {
    if (pending_uploads_.empty())
        return;
    std::vector<VkImageMemoryBarrier> from_undef;
    std::vector<VkImageMemoryBarrier> from_read;
    std::vector<VkImageMemoryBarrier> to_read;
    from_undef.reserve(pending_uploads_.size());
    from_read.reserve(pending_uploads_.size());
    to_read.reserve(pending_uploads_.size());
    for (const PendingUpload& u : pending_uploads_) {
        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = u.image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        if (u.is_new) {
            barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            barrier.srcAccessMask = 0;
            from_undef.push_back(barrier);
        } else {
            barrier.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            barrier.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            from_read.push_back(barrier);
        }
        barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        to_read.push_back(barrier);
    }
    if (!from_undef.empty())
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr,
                             static_cast<std::uint32_t>(from_undef.size()), from_undef.data());
    if (!from_read.empty())
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr,
                             static_cast<std::uint32_t>(from_read.size()), from_read.data());
    for (const PendingUpload& u : pending_uploads_) {
        VkBufferImageCopy copy{};
        copy.bufferOffset = u.staging_offset;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {u.width, u.height, 1};
        vkCmdCopyBufferToImage(cmd, u.staging, u.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                               &copy);
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, static_cast<std::uint32_t>(to_read.size()),
                         to_read.data());
    pending_uploads_.clear();
}

bool TextureCache::decode(const SpriteAtlas::Entry& source, std::uint64_t content_hash) {
    if (!decode_texture(source.info, vram_, vram_size_, palette_, g_decode_scratch))
        return false;
    if (source.needs_transform)
        texture_transform_.apply(source.info, content_hash, g_decode_scratch);
    return true;
}

void TextureCache::clear_scaled_sprites() {
    pending_sprite_dispatches_.clear();
    for (auto& [key, entry] : scaled_sprites_) free_entry(entry);
    scaled_sprites_.clear();
    scaled_sprite_bytes_ = 0;
    sprite_cache_full_ = false;
    g_sprite_pool.reset_offsets();
}

bool TextureCache::bind_image(Entry& entry) {
    VkDescriptorSetAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocate.descriptorPool = pool_;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &layout_;
    if (vkAllocateDescriptorSets(ctx_->device(), &allocate, &entry.set) != VK_SUCCESS)
        return false;
    VkDescriptorImageInfo image{entry.sampler, entry.view,
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = entry.set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(ctx_->device(), 1, &write, 0, nullptr);
    return true;
}

bool TextureCache::prepare_sprite_filter(SpriteFilter filter, unsigned scale) {
    if (!ctx_ || filter == SpriteFilter::None)
        return false;
    if (filter == SpriteFilter::LinearJoin) {
        if (scale != 1)
            return false;
        if (filter != sprite_filter_) {
            if (!scaled_sprites_.empty())
                vkDeviceWaitIdle(ctx_->device());
            clear_scaled_sprites();
            sprite_pipeline_ = VK_NULL_HANDLE;
            sprite_filter_ = filter;
            sprite_scale_ = 1;
        }
        return true;
    }
    const bool xbrz = filter == SpriteFilter::Xbrz;
    if (scale < 2 || scale > 6 || (!xbrz && scale != 2 && scale != 4))
        return false;
    if (!sprite_resources_attempted_) {
        sprite_resources_attempted_ = true;
        if (!create_sprite_filter_resources())
            return false;
    }
    if (!sprite_pipeline_layout_)
        return false;

    const unsigned min_scale = xbrz ? 2u : scale;
    auto& pipelines = sprite_pipelines_[xbrz ? 0 : 1];
    for (; scale >= min_scale; --scale) {
        auto& pipeline = pipelines[scale - 2];
        if (!pipeline.attempted) {
            pipeline.attempted = true;
            pipeline.handle = create_sprite_pipeline(filter, scale);
        }
        if (pipeline.handle) {
            if (sprite_pipeline_ != pipeline.handle) {
                // A change in factor or algorithm invalidates the filtered images.
                vkDeviceWaitIdle(ctx_->device());
                clear_scaled_sprites();
                sprite_pipeline_ = pipeline.handle;
                sprite_filter_ = filter;
                sprite_scale_ = scale;
            }
            return true;
        }
    }
    return false;
}

bool TextureCache::create_sprite_filter_resources() {
    std::uint32_t queue_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(ctx_->physical_device(), &queue_count, nullptr);
    std::vector<VkQueueFamilyProperties> queues(queue_count);
    vkGetPhysicalDeviceQueueFamilyProperties(ctx_->physical_device(), &queue_count, queues.data());
    VkFormatProperties format{};
    vkGetPhysicalDeviceFormatProperties(ctx_->physical_device(), VK_FORMAT_R8G8B8A8_UNORM, &format);
    if (ctx_->queue_family() >= queues.size() ||
        !(queues[ctx_->queue_family()].queueFlags & VK_QUEUE_COMPUTE_BIT) ||
        !(format.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
        return false;

    const auto dev = ctx_->device();
    const VkDescriptorSetLayoutBinding bindings[]{
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo layout{};
    layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layout.bindingCount = 2;
    layout.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(dev, &layout, nullptr, &sprite_layout_) != VK_SUCCESS)
        return false;
    const VkDescriptorPoolSize sizes[]{
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kMaxSpriteImages},
        {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kMaxSpriteImages},
    };
    VkDescriptorPoolCreateInfo pool{};
    pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool.maxSets = kMaxSpriteImages;
    pool.poolSizeCount = 2;
    pool.pPoolSizes = sizes;
    for (auto& sprite_pool : sprite_pools_) {
        if (vkCreateDescriptorPool(dev, &pool, nullptr, &sprite_pool) != VK_SUCCESS)
            return false;
    }
    const VkPushConstantRange constants{VK_SHADER_STAGE_COMPUTE_BIT, 0, 3 * sizeof(std::uint32_t)};
    VkPipelineLayoutCreateInfo pipeline_layout{};
    pipeline_layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pipeline_layout.setLayoutCount = 1;
    pipeline_layout.pSetLayouts = &sprite_layout_;
    pipeline_layout.pushConstantRangeCount = 1;
    pipeline_layout.pPushConstantRanges = &constants;
    return vkCreatePipelineLayout(dev, &pipeline_layout, nullptr, &sprite_pipeline_layout_) ==
           VK_SUCCESS;
}

VkPipeline TextureCache::create_sprite_pipeline(SpriteFilter filter, std::uint32_t scale) const {
    std::span<const std::uint32_t> shader;
    switch (filter) {
        case SpriteFilter::None:
        case SpriteFilter::LinearJoin:
            return VK_NULL_HANDLE;
        case SpriteFilter::Xbrz:
            shader = sprite_xbrz_comp;
            break;
        case SpriteFilter::LinearSoftening:
            shader = sprite_linear_softening_comp;
            break;
    }
    const auto dev = ctx_->device();
    VkShaderModuleCreateInfo code{};
    code.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    code.codeSize = shader.size_bytes();
    code.pCode = shader.data();
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(dev, &code, nullptr, &module) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    VkComputePipelineCreateInfo pipeline{};
    pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    const VkSpecializationMapEntry factor_entry{0, 0, sizeof scale};
    const VkSpecializationInfo specialization{1, &factor_entry, sizeof scale, &scale};
    pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.module = module;
    pipeline.stage.pName = "main";
    pipeline.stage.pSpecializationInfo = &specialization;
    pipeline.layout = sprite_pipeline_layout_;
    VkPipeline handle = VK_NULL_HANDLE;
    const auto result =
        vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &pipeline, nullptr, &handle);
    vkDestroyShaderModule(dev, module, nullptr);
    return result == VK_SUCCESS ? handle : VK_NULL_HANDLE;
}

VkDescriptorSet TextureCache::find_scaled_sprite(std::uint64_t key) const noexcept {
    const auto it = scaled_sprites_.find(key);
    return it == scaled_sprites_.end() ? VK_NULL_HANDLE : it->second.set;
}

TextureCache::SpriteCacheStats TextureCache::sprite_cache_stats() const noexcept {
    return {sprite_scale_,
            sprite_start_bytes_,
            scaled_sprite_bytes_,
            sprite_byte_limit(sprite_scale_),
            scaled_sprites_.size(),
            kMaxSpriteImages,
            sprite_dispatches - sprite_start_dispatches_,
            sprite_reset_after_limit_};
}

TextureCache::SpriteScaleResult TextureCache::scale_sprite(VkCommandBuffer cmd, std::uint64_t key,
                                                           unsigned width, unsigned height,
                                                           std::span<const std::uint32_t> pixels) {
    (void)cmd;
    const bool joined = sprite_filter_ == SpriteFilter::LinearJoin;
    if (!joined && !sprite_pipeline_)
        return {VK_NULL_HANDLE, SpriteFallback::NoPipeline};
    const auto budget = sprite_byte_limit(sprite_scale_);
    const auto bytes = pixels.size_bytes() * sprite_scale_ * sprite_scale_;
    if (bytes > budget)
        return {VK_NULL_HANDLE, SpriteFallback::ImageTooLarge, bytes};
    if (scaled_sprites_.size() >= kMaxSpriteImages) {
        sprite_cache_full_ = true;
        return {VK_NULL_HANDLE, SpriteFallback::CacheEntryLimit, bytes};
    }
    if (bytes > budget - scaled_sprite_bytes_) {
        sprite_cache_full_ = true;
        return {VK_NULL_HANDLE, SpriteFallback::CacheByteLimit, bytes};
    }
    VkBuffer source = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    void* mapped = nullptr;
    if (!g_staging_pools[frame_slot_].alloc(*ctx_, pixels.size_bytes(), source, offset, mapped))
        return {VK_NULL_HANDLE, SpriteFallback::StagingAllocation, bytes};
    std::memcpy(mapped, pixels.data(), pixels.size_bytes());

    const auto dev = ctx_->device();
    VkDescriptorSet compute_set = VK_NULL_HANDLE;
    if (!joined) {
        VkDescriptorSetAllocateInfo allocate{};
        allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocate.descriptorPool = sprite_pools_[frame_slot_];
        allocate.descriptorSetCount = 1;
        allocate.pSetLayouts = &sprite_layout_;
        if (vkAllocateDescriptorSets(dev, &allocate, &compute_set) != VK_SUCCESS)
            return {VK_NULL_HANDLE, SpriteFallback::ComputeDescriptor, bytes};
    }

    Entry entry;
    entry.info.width = width * sprite_scale_;
    entry.info.height = height * sprite_scale_;
    entry.sampler =
        sampler_for(joined || scaled_sprites_are_premultiplied() ? (1u << 13) : 0u, false);
    if (!entry.sampler)
        return {VK_NULL_HANDLE, SpriteFallback::SamplerCreation, bytes};
    const auto usage = joined ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : VK_IMAGE_USAGE_STORAGE_BIT;
    if (!create_image(entry, usage, true)) {
        free_entry(entry);
        return {VK_NULL_HANDLE, SpriteFallback::ImageAllocation, bytes};
    }
    if (!bind_image(entry)) {
        free_entry(entry);
        return {VK_NULL_HANDLE, SpriteFallback::SampledDescriptor, bytes};
    }

    if (joined) {
        // Reuse the guest texture transfer batch. Joined strips already contain final RGBA.
        pending_uploads_.push_back({entry.image, source, offset, width, height, true});
    } else {
        VkDescriptorBufferInfo src{source, 0, VK_WHOLE_SIZE};
        VkDescriptorImageInfo dst{VK_NULL_HANDLE, entry.view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet writes[2]{};
        for (unsigned i = 0; i < 2; ++i) {
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = compute_set;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
        }
        writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[0].pBufferInfo = &src;
        writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[1].pImageInfo = &dst;
        vkUpdateDescriptorSets(dev, 2, writes, 0, nullptr);

        pending_sprite_dispatches_.push_back(
            {compute_set, entry.image, width, height, static_cast<std::uint32_t>(offset / 4)});
    }
    ++sprite_dispatches;
    scaled_sprite_bytes_ += bytes;
    const auto set = entry.set;
    scaled_sprites_.emplace(key, std::move(entry));
    return {set, SpriteFallback::None, bytes};
}

void TextureCache::flush_sprite_dispatches(VkCommandBuffer cmd) {
    if (pending_sprite_dispatches_.empty())
        return;
    std::vector<VkImageMemoryBarrier> to_general;
    std::vector<VkImageMemoryBarrier> to_read;
    to_general.reserve(pending_sprite_dispatches_.size());
    to_read.reserve(pending_sprite_dispatches_.size());
    for (const PendingSpriteDispatch& d : pending_sprite_dispatches_) {
        VkImageMemoryBarrier barrier{};
        barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = d.image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        barrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        to_general.push_back(barrier);
        barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        to_read.push_back(barrier);
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
                         static_cast<std::uint32_t>(to_general.size()), to_general.data());
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sprite_pipeline_);
    for (const PendingSpriteDispatch& d : pending_sprite_dispatches_) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sprite_pipeline_layout_, 0, 1,
                                &d.compute_set, 0, nullptr);
        const std::uint32_t constants[]{d.width, d.height, d.offset_words};
        vkCmdPushConstants(cmd, sprite_pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                           sizeof constants, constants);
        vkCmdDispatch(cmd, (d.width + 7) / 8, (d.height + 7) / 8, 1);
    }
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr,
                         static_cast<std::uint32_t>(to_read.size()), to_read.data());
    pending_sprite_dispatches_.clear();
}

bool TextureCache::upload_page(VkCommandBuffer cmd, std::size_t index) {
    (void)cmd;
    if (index == atlas_pages_.size())
        atlas_pages_.emplace_back();
    auto& page = atlas_pages_[index];
    page.info.width = page.info.height = SpriteAtlas::kSide;
    // The shader snaps point samples to exact texel centres on this power-of-two page.
    // A single clamp/linear set therefore serves both samplers without descriptor rewrites.
    if (!page.set) {
        page.sampler = sampler_for(1u << 13, false);
        if (!page.sampler)
            return false;
    }
    if (!page.image || !page.set || atlas_.page_dirty(index)) {
        if (!upload(page, atlas_.page(index)))
            return false;
    }
    // On descriptor failure keep the image alive for the copy just recorded. Retry
    // binding next frame and use ordinary textures for this page in the meantime.
    return page.set || bind_image(page);
}

VkDescriptorSet TextureCache::ensure_sampler_set(Entry& entry, std::uint32_t tsp, bool tiled) {
    if (!entry.view)
        return VK_NULL_HANDLE;
    const std::uint32_t eff_tsp = entry.gpu_palette ? (tsp & ~(3u << 13)) : tsp;
    const std::uint32_t skey = tsp_sampler_key(eff_tsp) | (tiled ? 0x40u : 0u);
    for (const auto& [k, s] : entry.sampler_sets)
        if (k == skey)
            return s;
    VkSampler sampler = sampler_for(eff_tsp, tiled);
    if (!sampler)
        return VK_NULL_HANDLE;
    VkDescriptorSetAllocateInfo dsai{};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = pool_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &layout_;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(ctx_->device(), &dsai, &set) != VK_SUCCESS) {
        ++failed;
        error_ = "the descriptor pool is exhausted";
        return VK_NULL_HANDLE;
    }
    VkDescriptorImageInfo image{sampler, entry.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(ctx_->device(), 1, &write, 0, nullptr);
    entry.sampler_sets.emplace_back(skey, set);
    return set;
}

VkDescriptorSet TextureCache::find_descriptor(const Binding& binding,
                                              std::uint32_t tsp) const noexcept {
    if (binding.tile[3] > 0.0f || binding.cache_key == 0)
        return binding.set;
    const auto it = entries_.find(binding.cache_key);
    if (it == entries_.end())
        return VK_NULL_HANDLE;
    const std::uint32_t eff_tsp = binding.gpu_palette ? (tsp & ~(3u << 13)) : tsp;
    const std::uint32_t skey = tsp_sampler_key(eff_tsp) | (binding.tiled ? 0x40u : 0u);
    for (const auto& [k, s] : it->second.sampler_sets)
        if (k == skey)
            return s;
    return binding.set;
}

std::uint64_t TextureCache::content_hash(const Binding& binding, std::uint32_t tcw) const noexcept {
    if (!binding.gpu_palette)
        return binding.content_hash;
    const auto it = entries_.find(binding.cache_key);
    if (it == entries_.end() || !vram_)
        return 0;
    TextureInfo info = it->second.info;
    info.palette_base = palette_base_from_tcw(tcw, info.format);
    return texture_content_hash(info, vram_, vram_size_, palette_);
}

void TextureCache::prepare_frame(VkCommandBuffer cmd, const Frame& frame,
                                 const std::function<bool(const Polygon&)>& skip,
                                 std::unordered_map<std::uint64_t, Binding>& bindings) {
    ++frame_index_;
    flush_sprite_dispatches(cmd);
    atlas_.prepare(frame, sprite_vram(), sprite_palette(), texture_transform_, skip);
    // Count actual atlas pages rather than individual packed tiles, and evict incrementally.
    const std::size_t extra_pages =
        atlas_.page_count() > atlas_pages_.size() ? atlas_.page_count() - atlas_pages_.size() : 0;
    if (size() + extra_pages > kMaxTextures)
        evict_textures(extra_pages + 64, true);
    else if (entries_.size() > kEvictThreshold || ((frame_index_ & 15u) == 0 && !entries_.empty()))
        evict_textures(kMaxRoutineEvictions, false);

    std::size_t ready = 0;
    while (ready < atlas_.page_count() && ready < kMaxTextures && upload_page(cmd, ready)) ++ready;
    for (const auto& [key, entry] : atlas_.entries()) {
        if (entry.packed() && entry.page < ready) {
            bindings[key] = {atlas_pages_[entry.page].set, entry.hash, entry.tile, 0, false};
            ++decoded;
        } else {
            bindings[key] = get(cmd, entry);
        }
    }
    // Pre-create per-polygon sampler descriptor variants outside the render pass so
    // polygons sharing a texture with different FilterMode/Clamp/Flip each get their own sampler.
    for (const auto& list : frame.lists) {
        for (const Polygon& p : list) {
            if (!(p.pcw & 8u) || (skip && skip(p)))
                continue;
            const auto bit = bindings.find(SpriteAtlas::key(p));
            if (bit == bindings.end() || bit->second.tile[3] > 0.0f || !bit->second.cache_key)
                continue;
            if (auto eit = entries_.find(bit->second.cache_key); eit != entries_.end()) {
                const VkDescriptorSet set =
                    ensure_sampler_set(eit->second, p.tsp, bit->second.tiled);
                if (set && !bit->second.set)
                    bit->second.set = set;
            }
        }
    }
    if (palette_dirty_ && palette_entry_.image) {
        if (upload_raw(palette_entry_,
                       {reinterpret_cast<const std::uint8_t*>(palette_), sizeof palette_},
                       VK_FORMAT_R8G8B8A8_UNORM))
            palette_dirty_ = false;
    }
    flush_uploads(cmd);
}

TextureCache::Binding TextureCache::get(VkCommandBuffer cmd, const SpriteAtlas::Entry& source) {
    (void)cmd;
    if (!vram_ || !ctx_)
        return {};
    const bool gpu_pal = source.use_gpu_palette();
    const std::uint64_t key =
        gpu_pal ? gpu_palette_cache_key(source.tcw, source.tsp, source.info.stride)
                : source.cache_key();
    if (auto it = entries_.find(key); it != entries_.end()) {
        auto& e = it->second;
        e.last_used_frame = frame_index_;
        if (auto dit = g_dirty_keys.find(key); dit != g_dirty_keys.end()) {
            g_dirty_keys.erase(dit);
            if (e.image != VK_NULL_HANDLE) {
                const std::uint64_t chash =
                    e.gpu_palette ? texture_index_hash(e.info, vram_, vram_size_)
                                  : texture_content_hash(e.info, vram_, vram_size_, palette_);
                if (e.content_hash == chash) {
                    ++hits;
                    return {VK_NULL_HANDLE, e.content_hash, {}, key, source.tiled, e.gpu_palette};
                }
                const bool ok =
                    e.gpu_palette
                        ? (decode_palette_indices(e.info, vram_, vram_size_, g_index_scratch) &&
                           upload_raw(e, g_index_scratch, VK_FORMAT_R8_UNORM))
                    : e.native16
                        ? (decode_texture_16bit(e.info, vram_, vram_size_, g_16bit_scratch) &&
                           upload_raw(
                               e,
                               {reinterpret_cast<const std::uint8_t*>(g_16bit_scratch.data()),
                                g_16bit_scratch.size() * sizeof(std::uint16_t)},
                               e.vk_format))
                        : (decode(source, chash) && upload(e, g_decode_scratch));
                if (ok) {
                    e.content_hash = chash;
                    ++decoded;
                }
            }
            return {VK_NULL_HANDLE, e.content_hash, {}, key, source.tiled, e.gpu_palette};
        }
        ++hits;
        return {VK_NULL_HANDLE, e.content_hash, {}, key, source.tiled, e.gpu_palette};
    }

    if (size() >= kMaxTextures)
        evict_textures(64, true);
    if (size() >= kMaxTextures) {
        ++failed;
        error_ = "too many guest textures in one frame";
        return {};
    }

    const VkFormat native16_fmt =
        (!gpu_pal && source.valid && is_native_16bit_eligible(source.info, source.needs_transform))
            ? native16_formats_[static_cast<unsigned>(source.info.format)]
            : VK_FORMAT_UNDEFINED;
    const bool native16 = native16_fmt != VK_FORMAT_UNDEFINED;

    Entry e;
    e.info = source.info;
    e.gpu_palette = gpu_pal;
    e.native16 = native16;
    e.vk_format =
        gpu_pal ? VK_FORMAT_R8_UNORM : (native16 ? native16_fmt : VK_FORMAT_R8G8B8A8_UNORM);
    e.last_used_frame = frame_index_;
    const auto tcw = source.tcw, tsp = source.tsp;
    if (!source.valid) {
        if (std::getenv("DREAM_TEX_TRACE"))
            std::fprintf(stderr, "tex tcw=%08x tsp=%08x: describe failed\n", tcw, tsp);
        ++failed;
        entries_.emplace(key, std::move(e));  // remember the failure so it is not retried per frame
        return {};
    }
    const auto content_hash = gpu_pal ? texture_index_hash(e.info, vram_, vram_size_)
                                      : texture_content_hash(e.info, vram_, vram_size_, palette_);
    const bool decoded_ok =
        gpu_pal ? decode_palette_indices(e.info, vram_, vram_size_, g_index_scratch)
                : (native16 ? decode_texture_16bit(e.info, vram_, vram_size_, g_16bit_scratch)
                            : decode(source, content_hash));
    if (!decoded_ok) {
        if (std::getenv("DREAM_TEX_TRACE"))
            std::fprintf(stderr,
                         "tex tcw=%08x tsp=%08x: decode failed addr=%06x fmt=%d %ux%u pal=%d "
                         "stride=%u vq=%d\n",
                         tcw, tsp, e.info.address, static_cast<int>(e.info.format), e.info.width,
                         e.info.height, e.info.palette_base, e.info.stride, e.info.vq ? 1 : 0);
        ++failed;
        entries_.emplace(key, std::move(e));
        return {};
    }
    if (!gpu_pal && !native16 && std::getenv("DREAM_TEX_DUMP") && e.info.width == 256 &&
        e.info.height == 256) {
        static int dumped = 0;
        if (dumped < 6) {
            char name[160];
            std::snprintf(name, sizeof name, "build-win\\tex-%08x-%d.ppm", tcw, dumped);
            if (FILE* f = std::fopen(name, "wb")) {
                std::fprintf(f, "P6\n%u %u\n255\n", e.info.width, e.info.height);
                for (std::uint32_t px : g_decode_scratch) {
                    const unsigned char rgb[3] = {(unsigned char)(px & 0xFF),
                                                  (unsigned char)((px >> 8) & 0xFF),
                                                  (unsigned char)((px >> 16) & 0xFF)};
                    std::fwrite(rgb, 1, 3, f);
                }
                std::fclose(f);
                ++dumped;
            }
        }
    }
    const bool uploaded_ok =
        gpu_pal
            ? upload_raw(e, g_index_scratch, VK_FORMAT_R8_UNORM)
            : (native16 ? upload_raw(e,
                                     {reinterpret_cast<const std::uint8_t*>(g_16bit_scratch.data()),
                                      g_16bit_scratch.size() * sizeof(std::uint16_t)},
                                     e.vk_format)
                        : upload(e, g_decode_scratch));
    if (!uploaded_ok) {
        ++failed;
        entries_.emplace(key, std::move(e));
        return {};
    }

    ++decoded;
    e.content_hash = content_hash;
    const Binding binding{VK_NULL_HANDLE, e.content_hash, {}, key, source.tiled, gpu_pal};
    entries_.emplace(key, std::move(e));
    return binding;
}

VkDescriptorSet TextureCache::fallback(VkCommandBuffer cmd) {
    if (fallback_.set)
        return fallback_.set;
    fallback_.info = TextureInfo{};
    fallback_.info.width = 1;
    fallback_.info.height = 1;
    const std::vector<std::uint32_t> white{0xFFFFFFFFu};
    if (!upload(fallback_, white))
        return VK_NULL_HANDLE;
    flush_uploads(cmd);
    fallback_.sampler = sampler_for(0, false);
    VkDescriptorSetAllocateInfo dsai{};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = pool_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &layout_;
    if (vkAllocateDescriptorSets(ctx_->device(), &dsai, &fallback_.set) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    VkDescriptorImageInfo image{};
    image.sampler = fallback_.sampler;
    image.imageView = fallback_.view;
    image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = fallback_.set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(ctx_->device(), 1, &write, 0, nullptr);
    return fallback_.set;
}

void TextureCache::destroy() {
    if (!ctx_ || !ctx_->device())
        return;
    const auto* timings = std::getenv("AW_U4_TIMINGS");
    if (timings && std::strcmp(timings, "1") == 0) {
        // Slot peaks need not occur at the same time. Capacities are in bytes.
        VkDeviceSize staging = 0, high = 0;
        for (const auto& pool : g_staging_pools) {
            staging += pool.reserved();
            high += pool.peak();
        }
        std::fprintf(stderr, "AW_VK_SLAB staging=%llu slot_peaks=%llu\n",
                     static_cast<unsigned long long>(staging),
                     static_cast<unsigned long long>(high));
    }
    invalidate();
    free_entry(fallback_);
    fallback_ = {};
    free_entry(palette_entry_);
    palette_entry_ = {};
    palette_dirty_ = true;
    for (auto& pool : g_staging_pools) pool.destroy();
    g_vram_pool.destroy(ctx_->device());
    g_sprite_pool.destroy(ctx_->device());
    for (auto& pipelines : sprite_pipelines_)
        for (auto& pipeline : pipelines) {
            if (pipeline.handle)
                vkDestroyPipeline(ctx_->device(), pipeline.handle, nullptr);
            pipeline = {};
        }
    if (sprite_pipeline_layout_)
        vkDestroyPipelineLayout(ctx_->device(), sprite_pipeline_layout_, nullptr);
    for (auto& sprite_pool : sprite_pools_) {
        if (sprite_pool) {
            vkDestroyDescriptorPool(ctx_->device(), sprite_pool, nullptr);
            sprite_pool = VK_NULL_HANDLE;
        }
    }
    if (sprite_layout_)
        vkDestroyDescriptorSetLayout(ctx_->device(), sprite_layout_, nullptr);
    sprite_pipeline_ = VK_NULL_HANDLE;
    sprite_filter_ = SpriteFilter::None;
    sprite_pipeline_layout_ = VK_NULL_HANDLE;
    sprite_layout_ = VK_NULL_HANDLE;
    frame_slot_ = 0;
    sprite_scale_ = 0;
    sprite_resources_attempted_ = false;
    for (auto& [key, sampler] : samplers_) vkDestroySampler(ctx_->device(), sampler, nullptr);
    samplers_.clear();
    if (pool_) {
        vkDestroyDescriptorPool(ctx_->device(), pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
    }
    ctx_ = nullptr;
}

}  // namespace dream::render::vk
