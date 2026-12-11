// See texture_cache.h.
#include "dream/render/vk/texture_cache.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_set>
#include <utility>

#include "dream/render/tsp.h"

#include "sprite_linear_softening_comp.h"
#include "sprite_scale_nx_plus_comp.h"
#include "sprite_xbrz_comp.h"

namespace dream::render::vk {

namespace {

constexpr std::uint32_t kMaxTextures = 8192;
constexpr std::uint32_t kMaxSpriteImages = 2048;

constexpr std::size_t sprite_byte_limit(unsigned level) noexcept {
    return (level == 6 ? 64u : 48u) * 1024 * 1024;
}

// Keys whose backing VRAM or palette bank changed since they were last uploaded.
// Marked dirty in invalidate_range() / set_palette() and updated in-place via
// vkCmdCopyBufferToImage on next use, avoiding per-frame vkDeviceWaitIdle +
// vkAllocateMemory + vkCreateImage churn.
std::unordered_set<std::uint64_t> g_dirty_keys;
std::vector<std::uint32_t> g_decode_scratch;

// Shared linear staging buffer pool for all texture uploads: replaces per-texture HostBuffers
// (which previously created a separate vkAllocateMemory + vkMapMemory per texture). Reset once
// per frame in begin_frame() after Offscreen's fence confirms the previous frame's copies are
// complete.
class StagingPool {
public:
    static constexpr VkDeviceSize kChunkSize = 8ull * 1024 * 1024;  // 8 MB per chunk
    static constexpr VkDeviceSize kAlign = 256;

    void reset_frame() noexcept {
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
        chunk_idx_ = chunks_.size() - 1;
        out_buf = c.handle();
        out_off = 0;
        out_ptr = c.mapped();
        offset_ = aligned_bytes;
        return true;
    }

    void destroy() {
        chunks_.clear();
        chunk_idx_ = 0;
        offset_ = 0;
    }

private:
    std::vector<HostBuffer> chunks_;
    std::size_t chunk_idx_ = 0;
    VkDeviceSize offset_ = 0;
};

// Device-local memory slab sub-allocator for cached VkImages: collapses thousands of individual
// vkAllocateMemory() calls (which hit Windows WDDM's 4096-allocation ceiling and cause stage-load
// stutters) into a handful of 16 MB slabs.
class VramSlabPool {
public:
    static constexpr VkDeviceSize kSlabSize = 16ull * 1024 * 1024;  // 16 MB per slab

    bool alloc(const Context& ctx, const VkMemoryRequirements& req, VkDeviceMemory& out_mem,
               VkDeviceSize& out_off) {
        const std::uint32_t type = find_memory_type(ctx.physical_device(), req.memoryTypeBits,
                                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type == UINT32_MAX)
            return false;
        const VkDeviceSize align = std::max<VkDeviceSize>(1, req.alignment);
        for (Slab& s : slabs_) {
            if (s.memory_type != type)
                continue;
            const VkDeviceSize off = (s.offset + align - 1) & ~(align - 1);
            if (off + req.size <= s.size) {
                s.offset = off + req.size;
                out_mem = s.memory;
                out_off = off;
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
        slabs_.push_back({mem, type, alloc_size, req.size});
        out_mem = mem;
        out_off = 0;
        return true;
    }

    // Reclaims all sub-allocations after every cached VkImage has been destroyed (invalidate()).
    void reset_offsets() noexcept {
        for (Slab& s : slabs_) s.offset = 0;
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
    };
    std::vector<Slab> slabs_;
};

StagingPool g_staging_pool;
VramSlabPool g_vram_pool;
VramSlabPool g_sprite_pool;

// Fast FNV-1a content hash over the texture's raw VRAM bytes and (for indexed formats) its
// palette slice, inspired by Demul's per-texture CRC check: skips CPU decode and GPU upload
// whenever a 4 KB dirty page touches neighbouring tiles whose bytes did not actually change.
std::uint64_t texture_content_hash(const TextureInfo& info, const std::uint8_t* vram,
                                   std::size_t vram_size, const std::uint32_t* palette) noexcept {
    std::uint64_t h = 14695981039346656037ull;
    const auto mix = [&](const void* ptr, std::size_t n) {
        const auto* p = static_cast<const std::uint8_t*>(ptr);
        while (n >= 8) {
            std::uint64_t v;
            std::memcpy(&v, p, 8);
            h = (h ^ v) * 1099511628211ull;
            p += 8;
            n -= 8;
        }
        while (n--) {
            h = (h ^ *p++) * 1099511628211ull;
        }
    };
    const std::uint32_t bytes = info.size_bytes();
    if (bytes > 0 && static_cast<std::size_t>(info.address) + bytes <= vram_size)
        mix(vram + info.address, bytes);
    if (info.format == PixelFormat::Palette4)
        mix(palette + info.palette_base, 16 * sizeof(std::uint32_t));
    else if (info.format == PixelFormat::Palette8)
        mix(palette + info.palette_base, 256 * sizeof(std::uint32_t));
    return h;
}

void reupload_image(VkCommandBuffer cmd, VkBuffer staging, VkDeviceSize staging_offset,
                    VkImage image, std::uint32_t width, std::uint32_t height) {
    VkImageMemoryBarrier to_dst{};
    to_dst.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_dst.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_dst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_dst.image = image;
    to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    to_dst.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &to_dst);

    VkBufferImageCopy copy{};
    copy.bufferOffset = staging_offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {width, height, 1};
    vkCmdCopyBufferToImage(cmd, staging, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

    VkImageMemoryBarrier to_read = to_dst;
    to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &to_read);
}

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
    size.descriptorCount = kMaxTextures;
    VkDescriptorPoolCreateInfo dpci{};
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = kMaxTextures;
    dpci.poolSizeCount = 1;
    dpci.pPoolSizes = &size;
    dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    if (vkCreateDescriptorPool(ctx.device(), &dpci, nullptr, &pool_) != VK_SUCCESS) {
        error_ = "vkCreateDescriptorPool failed";
        return false;
    }
    return true;
}

void TextureCache::set_memory(const std::uint8_t* vram, std::size_t vram_size,
                              const std::uint32_t* palette_ram, PaletteFormat palette_format) {
    vram_ = vram;
    vram_size_ = vram_size;
    if (palette_ram)
        unpack_palette(palette_ram, palette_format, palette_);
    invalidate();
}

void TextureCache::set_texture_transform(TextureTransform transform) {
    if (!entries_.empty())
        invalidate();
    texture_transform_ = std::move(transform);
}

void TextureCache::begin_frame() noexcept {
    g_staging_pool.reset_frame();
    if (sprite_pool_)
        vkResetDescriptorPool(ctx_->device(), sprite_pool_, 0);
    sprite_reset_after_limit_ = sprite_cache_full_;
    if (sprite_reset_after_limit_)
        clear_scaled_sprites();
    sprite_start_bytes_ = scaled_sprite_bytes_;
    sprite_start_dispatches_ = sprite_dispatches;
}

void TextureCache::invalidate() {
    if (!ctx_ || !ctx_->device())
        return;
    vkDeviceWaitIdle(ctx_->device());
    for (auto& [key, e] : entries_) free_entry(e);
    entries_.clear();
    g_dirty_keys.clear();
    g_vram_pool.reset_offsets();
    clear_scaled_sprites();
}

void TextureCache::free_entry(Entry& e) {
    if (e.set)
        vkFreeDescriptorSets(ctx_->device(), pool_, 1, &e.set);
    if (e.view)
        vkDestroyImageView(ctx_->device(), e.view, nullptr);
    if (e.image)
        vkDestroyImage(ctx_->device(), e.image, nullptr);
    if (e.memory)
        vkFreeMemory(ctx_->device(), e.memory, nullptr);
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
    // Only mark indexed textures whose palette window actually changed; non-indexed textures
    // (1555/565/4444/YUV backgrounds) are untouched and never re-decoded or reallocated.
    for (const auto& [key, e] : entries_) {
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

bool TextureCache::create_image(Entry& e, VkImageUsageFlags usage, bool sprite) {
    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = VK_FORMAT_R8G8B8A8_UNORM;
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
    if (&e == &fallback_) {
        // Fallback survives invalidate(), so keep its single tiny allocation outside the slab pool.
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
        if (!(sprite ? g_sprite_pool : g_vram_pool).alloc(*ctx_, req, slab_mem, slab_off))
            return false;
        if (vkBindImageMemory(ctx_->device(), e.image, slab_mem, slab_off) != VK_SUCCESS)
            return false;
    }

    VkImageViewCreateInfo vci{};
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = e.image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = VK_FORMAT_R8G8B8A8_UNORM;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(ctx_->device(), &vci, nullptr, &e.view) != VK_SUCCESS)
        return false;
    return true;
}
bool TextureCache::upload(VkCommandBuffer cmd, Entry& e, const std::vector<std::uint32_t>& pixels) {
    const VkDeviceSize bytes = pixels.size() * 4;
    VkBuffer staging_buf = VK_NULL_HANDLE;
    VkDeviceSize staging_off = 0;
    void* staging_ptr = nullptr;
    if (!g_staging_pool.alloc(*ctx_, bytes, staging_buf, staging_off, staging_ptr))
        return false;
    std::memcpy(staging_ptr, pixels.data(), static_cast<std::size_t>(bytes));

    if (!create_image(e, VK_IMAGE_USAGE_TRANSFER_DST_BIT, false))
        return false;
    VkImageMemoryBarrier to_dst{};
    to_dst.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_dst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_dst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_dst.image = e.image;
    to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                         0, nullptr, 0, nullptr, 1, &to_dst);

    VkBufferImageCopy copy{};
    copy.bufferOffset = staging_off;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {e.info.width, e.info.height, 1};
    vkCmdCopyBufferToImage(cmd, staging_buf, e.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                           &copy);

    VkImageMemoryBarrier to_read = to_dst;
    to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &to_read);

    return true;
}

bool TextureCache::decode(const TextureInfo& info, std::uint64_t content_hash) {
    if (!decode_texture(info, vram_, vram_size_, palette_, g_decode_scratch))
        return false;
    if (texture_transform_)
        texture_transform_(info, content_hash, g_decode_scratch);
    return true;
}

bool TextureCache::read_sprite_tile(const TextureInfo& info, unsigned x, unsigned y,
                                    std::span<std::uint32_t, 256> pixels) const noexcept {
    if (!vram_ || info.format != PixelFormat::Palette4 || info.vq || info.mipmapped ||
        x % 16 != 0 || y % 16 != 0 || x + 16 > info.width || y + 16 > info.height ||
        static_cast<std::size_t>(info.address) + info.size_bytes() > vram_size_)
        return false;
    // An aligned 16x16 block in a twiddled atlas uses the same low Morton bits
    // as a standalone tile. Compute the tile base once instead of once per texel.
    static const auto offsets = [] {
        std::array<unsigned, 256> result{};
        for (unsigned i = 0; i < result.size(); ++i)
            result[i] = twiddle_index(i % 16, i / 16, 16, 16);
        return result;
    }();
    const auto* source = vram_ + info.address;
    if (info.twiddled)
        source += twiddle_index(x, y, info.width, info.height) / 2;
    for (unsigned i = 0; i < pixels.size(); ++i) {
        const auto offset = info.twiddled ? offsets[i] : (y + i / 16) * info.width + x + i % 16;
        const auto index = (source[offset / 2] >> ((offset & 1u) * 4u)) & 15u;
        pixels[i] = palette_[info.palette_base + index];
    }
    return true;
}

void TextureCache::clear_scaled_sprites() {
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
    const bool xbrz = filter == SpriteFilter::Xbrz;
    if (!ctx_ || scale < 2 || scale > 6 || (!xbrz && scale != 2 && scale != 4))
        return false;
    if (!sprite_resources_attempted_) {
        sprite_resources_attempted_ = true;
        if (!create_sprite_filter_resources())
            return false;
    }
    if (!sprite_pipeline_layout_)
        return false;

    const unsigned min_scale = xbrz ? 2u : scale;
    auto& pipelines = sprite_pipelines_[static_cast<unsigned>(filter)];
    for (; scale >= min_scale; --scale) {
        auto& pipeline = pipelines[scale - 2];
        if (!pipeline.attempted) {
            pipeline.attempted = true;
            pipeline.handle = create_sprite_pipeline(filter, scale);
        }
        if (pipeline.handle) {
            if (sprite_pipeline_ != pipeline.handle) {
                // A change in factor or algorithm invalidates the filtered images.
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
    if (vkCreateDescriptorPool(dev, &pool, nullptr, &sprite_pool_) != VK_SUCCESS)
        return false;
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
        case SpriteFilter::ScaleNxPlus:
            shader = sprite_scale_nx_plus_comp;
            break;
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
    if (!sprite_pipeline_)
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
    if (!g_staging_pool.alloc(*ctx_, pixels.size_bytes(), source, offset, mapped))
        return {VK_NULL_HANDLE, SpriteFallback::StagingAllocation, bytes};
    std::memcpy(mapped, pixels.data(), pixels.size_bytes());

    VkDescriptorSetAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocate.descriptorPool = sprite_pool_;
    allocate.descriptorSetCount = 1;
    allocate.pSetLayouts = &sprite_layout_;
    VkDescriptorSet compute_set = VK_NULL_HANDLE;
    const auto dev = ctx_->device();
    if (vkAllocateDescriptorSets(dev, &allocate, &compute_set) != VK_SUCCESS)
        return {VK_NULL_HANDLE, SpriteFallback::ComputeDescriptor, bytes};

    Entry entry;
    entry.info.width = width * sprite_scale_;
    entry.info.height = height * sprite_scale_;
    entry.sampler = sampler_for(scaled_sprites_are_premultiplied() ? (1u << 13) : 0u, false);
    if (!entry.sampler)
        return {VK_NULL_HANDLE, SpriteFallback::SamplerCreation, bytes};
    if (!create_image(entry, VK_IMAGE_USAGE_STORAGE_BIT, true)) {
        free_entry(entry);
        return {VK_NULL_HANDLE, SpriteFallback::ImageAllocation, bytes};
    }
    if (!bind_image(entry)) {
        free_entry(entry);
        return {VK_NULL_HANDLE, SpriteFallback::SampledDescriptor, bytes};
    }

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

    VkImageMemoryBarrier image{};
    image.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    image.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    image.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    image.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    image.image = entry.image;
    image.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    image.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &image);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sprite_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sprite_pipeline_layout_, 0, 1,
                            &compute_set, 0, nullptr);
    const std::uint32_t constants[]{width, height, static_cast<std::uint32_t>(offset / 4)};
    vkCmdPushConstants(cmd, sprite_pipeline_layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0,
                       sizeof constants, constants);
    vkCmdDispatch(cmd, (width + 7) / 8, (height + 7) / 8, 1);
    image.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    image.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    image.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    image.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1,
                         &image);

    ++sprite_dispatches;
    scaled_sprite_bytes_ += bytes;
    const auto set = entry.set;
    scaled_sprites_.emplace(key, std::move(entry));
    return {set, SpriteFallback::None, bytes};
}

TextureCache::Binding TextureCache::get(VkCommandBuffer cmd, std::uint32_t tcw, std::uint32_t tsp,
                                        bool tiled) {
    if (!vram_ || !ctx_)
        return {};
    // The size lives in the TSP word, the rest in the TCW; together they identify the texture, and
    // the addressing the polygons need decides the sampler bound with it.
    const std::uint64_t key =
        (static_cast<std::uint64_t>(tcw) << 32) | (tsp & 0x3Fu) | (tiled ? 0x40u : 0u);
    if (auto it = entries_.find(key); it != entries_.end()) {
        auto& e = it->second;
        if (auto dit = g_dirty_keys.find(key); dit != g_dirty_keys.end()) {
            g_dirty_keys.erase(dit);
            if (e.image != VK_NULL_HANDLE) {
                const std::uint64_t chash =
                    texture_content_hash(e.info, vram_, vram_size_, palette_);
                if (e.content_hash == chash) {
                    ++hits;
                    return {e.set, e.content_hash};
                }
                if (decode(e.info, chash)) {
                    VkBuffer staging_buf = VK_NULL_HANDLE;
                    VkDeviceSize staging_off = 0;
                    void* staging_ptr = nullptr;
                    const VkDeviceSize bytes = g_decode_scratch.size() * 4;
                    if (g_staging_pool.alloc(*ctx_, bytes, staging_buf, staging_off, staging_ptr)) {
                        std::memcpy(staging_ptr, g_decode_scratch.data(),
                                    static_cast<std::size_t>(bytes));
                        reupload_image(cmd, staging_buf, staging_off, e.image, e.info.width,
                                       e.info.height);
                        e.content_hash = chash;
                        ++decoded;
                    }
                }
            }
            return {e.set, e.content_hash};
        }
        ++hits;
        return {e.set, e.content_hash};
    }

    // Reclaim dirty (already-overwritten) entries before the descriptor pool runs out.
    if (entries_.size() >= kMaxTextures - 32) {
        if (!g_dirty_keys.empty()) {
            vkDeviceWaitIdle(ctx_->device());
            for (std::uint64_t dk : g_dirty_keys) {
                if (auto dit = entries_.find(dk); dit != entries_.end()) {
                    free_entry(dit->second);
                    entries_.erase(dit);
                }
            }
            g_dirty_keys.clear();
        }
        if (entries_.size() >= kMaxTextures - 32)
            invalidate();
    }

    Entry e;
    if (!describe_texture(tcw, tsp, 0, e.info)) {
        if (std::getenv("DREAM_TEX_TRACE"))
            std::fprintf(stderr, "tex tcw=%08x tsp=%08x: describe failed\n", tcw, tsp);
        ++failed;
        entries_.emplace(key, std::move(e));  // remember the failure so it is not retried per frame
        return {};
    }
    const auto content_hash = texture_content_hash(e.info, vram_, vram_size_, palette_);
    if (!decode(e.info, content_hash)) {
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
    if (std::getenv("DREAM_TEX_DUMP") && e.info.width == 256 && e.info.height == 256) {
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
    if (!upload(cmd, e, g_decode_scratch)) {
        ++failed;
        entries_.emplace(key, std::move(e));
        return {};
    }
    e.sampler = sampler_for(tsp, tiled);

    VkDescriptorSetAllocateInfo dsai{};
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = pool_;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts = &layout_;
    if (vkAllocateDescriptorSets(ctx_->device(), &dsai, &e.set) != VK_SUCCESS) {
        ++failed;
        error_ = "the descriptor pool is exhausted";
        entries_.emplace(key, std::move(e));
        return {};
    }
    VkDescriptorImageInfo image{};
    image.sampler = e.sampler;
    image.imageView = e.view;
    image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = e.set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    vkUpdateDescriptorSets(ctx_->device(), 1, &write, 0, nullptr);

    ++decoded;
    e.content_hash = content_hash;
    const Binding binding{e.set, e.content_hash};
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
    if (!upload(cmd, fallback_, white))
        return VK_NULL_HANDLE;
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
    invalidate();
    if (fallback_.view)
        vkDestroyImageView(ctx_->device(), fallback_.view, nullptr);
    if (fallback_.image)
        vkDestroyImage(ctx_->device(), fallback_.image, nullptr);
    if (fallback_.memory)
        vkFreeMemory(ctx_->device(), fallback_.memory, nullptr);
    fallback_.staging.destroy();
    fallback_.set = VK_NULL_HANDLE;
    fallback_.sampler = VK_NULL_HANDLE;
    g_staging_pool.destroy();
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
    if (sprite_pool_)
        vkDestroyDescriptorPool(ctx_->device(), sprite_pool_, nullptr);
    if (sprite_layout_)
        vkDestroyDescriptorSetLayout(ctx_->device(), sprite_layout_, nullptr);
    sprite_pipeline_ = VK_NULL_HANDLE;
    sprite_filter_ = SpriteFilter::ScaleNxPlus;
    sprite_pipeline_layout_ = VK_NULL_HANDLE;
    sprite_pool_ = VK_NULL_HANDLE;
    sprite_layout_ = VK_NULL_HANDLE;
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
