// Persistent guest textures, per-frame sprite atlas pages and filtered sprites.
// The three paths share staging space but have separate invalidation rules.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "dream/render/sprite_atlas.h"
#include "dream/render/sprite_filter.h"
#include "dream/render/texture.h"
#include "dream/render/vk/context.h"
#include "dream/render/vk/resources.h"

#include <vulkan/vulkan.h>

namespace dream::render::vk {

class TextureCache {
public:
    struct Binding {
        VkDescriptorSet set = VK_NULL_HANDLE;
        std::uint64_t content_hash = 0;
        std::array<float, 4> tile{};
        std::uint64_t cache_key = 0;
        bool tiled = false;
        bool gpu_palette = false;
    };
    using SpriteFallback = render::SpriteFallback;
    struct SpriteScaleResult {
        VkDescriptorSet set = VK_NULL_HANDLE;
        SpriteFallback fallback = SpriteFallback::None;
        std::size_t requested_bytes = 0;
    };
    using SpriteFilter = render::SpriteFilter;
    using SpriteCacheStats = render::SpriteCacheStats;
    using TextureTransform =
        std::function<void(const TextureInfo&, std::uint64_t, std::span<std::uint32_t>)>;

    TextureCache() = default;
    ~TextureCache();
    TextureCache(const TextureCache&) = delete;
    TextureCache& operator=(const TextureCache&) = delete;

    bool create(Context& ctx, VkDescriptorSetLayout layout);
    void destroy();

    static constexpr std::size_t kFramesInFlight = 2;

    // Resets the shared per-frame staging buffer cursor for `slot`. Call at the start of each
    // frame's upload pass after that slot's previous command buffer has completed on the GPU.
    void begin_frame(std::size_t slot = 0) noexcept;

    // Points the cache at the guest's video and palette memory. Both are borrowed, not copied.
    void set_memory(const std::uint8_t* vram, std::size_t vram_size,
                    const std::uint32_t* palette_ram, PaletteFormat palette_format);
    // The transform receives the hash of the original VRAM bytes and the decoded RGBA pixels.
    // It is applied before upload, only when the guest texture needs to be decoded.
    void set_texture_transform(TextureTransform transform);
    // Drops everything, for instance after the guest rewrites palette memory.
    void invalidate();
    // Re-reads palette memory and drops everything only if it actually changed. A title rewrites
    // the palette registers far more often than it changes what is in them, and dropping the cache
    // every frame would decode every texture every frame. Returns true when it invalidated.
    bool set_palette(const std::uint32_t* palette_ram, PaletteFormat format);
    // Drops the textures whose pixels lie in [begin, end) of video memory. This is what makes a
    // render to texture work: the frame the renderer just wrote back into video memory has to
    // replace whatever the cache decoded from those bytes before. It is also the test that tells a
    // render to texture apart from ordinary double buffering, because a double-buffered title
    // never samples the buffer it just wrote. Returns the number dropped.
    std::size_t invalidate_range(std::uint32_t begin, std::uint32_t end);

    // Called after sprite filtering, outside the render pass. Each skipped draw already
    // has a scaled sprite. Another use of the same guest texture may still need a binding.
    void prepare_frame(VkCommandBuffer cmd, const Frame& frame,
                       const std::function<bool(const Polygon&)>& skip,
                       std::unordered_map<std::uint64_t, Binding>& bindings);
    // Looks up the descriptor set matching this polygon's TSP sampler bits.
    // All variant sets are populated during prepare_frame().
    VkDescriptorSet find_descriptor(const Binding& binding, std::uint32_t tsp) const noexcept;
    // Returns the full content hash including the active palette slice for GPU-palette entries.
    std::uint64_t content_hash(const Binding& binding, std::uint32_t tcw) const noexcept;
    // Descriptor image info for the persistent 1024x1 RGBA8 GPU palette lookup table.
    VkDescriptorImageInfo palette_descriptor_info() const noexcept {
        return {palette_entry_.sampler, palette_entry_.view,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    }
    // Selects a 2x or 4x integer filter, or an xBRZ pipeline from 2x through 6x.
    // Call after the last draw using the sprite cache has completed.
    std::span<const std::uint8_t> sprite_vram() const noexcept { return {vram_, vram_size_}; }
    std::span<const std::uint32_t, 1024> sprite_palette() const noexcept { return palette_; }
    bool prepare_sprite_filter(SpriteFilter filter, unsigned scale);
    // xBRZ stores premultiplied RGBA for sampling. The integer filters store straight RGBA.
    bool scaled_sprites_are_premultiplied() const noexcept {
        return sprite_filter_ == SpriteFilter::Xbrz;
    }
    VkDescriptorSet find_scaled_sprite(std::uint64_t key) const noexcept;
    SpriteScaleResult scale_sprite(VkCommandBuffer cmd, std::uint64_t key, unsigned width,
                                   unsigned height, std::span<const std::uint32_t> pixels);
    void flush_sprite_dispatches(VkCommandBuffer cmd);
    SpriteCacheStats sprite_cache_stats() const noexcept;
    std::uint64_t sprite_dispatches = 0;

    // A 1x1 opaque white texture, bound when a polygon's own texture could not be decoded. The
    // shader is told not to sample, but Vulkan still wants a valid set bound, and a white texel
    // means a stray sample changes nothing.
    VkDescriptorSet fallback(VkCommandBuffer cmd);

    std::size_t size() const noexcept { return entries_.size() + atlas_pages_.size(); }
    std::uint32_t decoded = 0, failed = 0, hits = 0;
    // Textures dropped because the renderer wrote over them: a non-zero count means the title
    // really is rendering to a texture rather than merely double buffering.
    std::uint32_t overwritten = 0;
    const std::string& error() const noexcept { return error_; }

private:
    // HostBuffer owns a mapping, so an Entry moves but never copies.
    struct Entry {
        Entry() = default;
        Entry(Entry&&) noexcept = default;
        Entry& operator=(Entry&&) noexcept = default;
        Entry(const Entry&) = delete;
        Entry& operator=(const Entry&) = delete;

        VkImage image = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
        VkDescriptorSet set = VK_NULL_HANDLE;
        std::vector<std::pair<std::uint32_t, VkDescriptorSet>> sampler_sets;
        HostBuffer staging;
        TextureInfo info;
        std::uint64_t content_hash = 0;
        std::uint64_t last_used_frame = 0;
        std::size_t slab_index = ~std::size_t{0};
        std::uint64_t slab_offset = 0;
        std::uint64_t slab_size = 0;
        bool gpu_palette = false;
        bool native16 = false;
        VkFormat vk_format = VK_FORMAT_R8G8B8A8_UNORM;
        bool image_initialized = false;
    };

    struct PendingUpload {
        VkImage image = VK_NULL_HANDLE;
        VkBuffer staging = VK_NULL_HANDLE;
        VkDeviceSize staging_offset = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        bool is_new = false;
    };

    void free_entry(Entry& e);
    void clear_guest_textures();
    void evict_textures(std::size_t target, bool allow_wait);
    Binding get(VkCommandBuffer cmd, const SpriteAtlas::Entry& source);
    VkDescriptorSet ensure_sampler_set(Entry& entry, std::uint32_t tsp, bool tiled);
    bool upload_page(VkCommandBuffer cmd, std::size_t index);
    VkSampler sampler_for(std::uint32_t tsp, bool tiled);
    bool decode(const TextureInfo& info, std::uint64_t content_hash);
    bool upload(Entry& entry, std::span<const std::uint32_t> pixels);
    bool upload_raw(Entry& entry, std::span<const std::uint8_t> data, VkFormat format);
    void flush_uploads(VkCommandBuffer cmd);
    bool create_image(Entry& entry, VkImageUsageFlags usage, bool sprite,
                      VkFormat format = VK_FORMAT_R8G8B8A8_UNORM);
    bool bind_image(Entry& entry);
    void clear_scaled_sprites();
    bool create_sprite_filter_resources();
    VkPipeline create_sprite_pipeline(SpriteFilter filter, std::uint32_t scale) const;

    Context* ctx_ = nullptr;
    VkDescriptorSetLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    std::unordered_map<std::uint64_t, Entry> entries_;
    std::vector<PendingUpload> pending_uploads_;
    SpriteAtlas atlas_;
    std::vector<Entry> atlas_pages_;
    struct PendingSpriteDispatch {
        VkDescriptorSet compute_set = VK_NULL_HANDLE;
        VkImage image = VK_NULL_HANDLE;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint32_t offset_words = 0;
    };

    std::unordered_map<std::uint64_t, Entry> scaled_sprites_;
    std::vector<PendingSpriteDispatch> pending_sprite_dispatches_;
    VkDescriptorSetLayout sprite_layout_ = VK_NULL_HANDLE;
    std::array<VkDescriptorPool, kFramesInFlight> sprite_pools_{};
    std::size_t frame_slot_ = 0;
    std::uint64_t frame_index_ = 0;
    VkPipelineLayout sprite_pipeline_layout_ = VK_NULL_HANDLE;
    struct SpritePipeline {
        VkPipeline handle = VK_NULL_HANDLE;
        bool attempted = false;
    };
    // One row per SpriteFilter, with columns for 2x through 6x.
    std::array<std::array<SpritePipeline, 5>, 3> sprite_pipelines_{};
    VkPipeline sprite_pipeline_ = VK_NULL_HANDLE;
    SpriteFilter sprite_filter_ = SpriteFilter::ScaleNxPlus;
    std::uint32_t sprite_scale_ = 0;
    std::size_t scaled_sprite_bytes_ = 0;
    std::size_t sprite_start_bytes_ = 0;
    std::uint64_t sprite_start_dispatches_ = 0;
    bool sprite_reset_after_limit_ = false;
    bool sprite_cache_full_ = false;
    bool sprite_resources_attempted_ = false;
    std::unordered_map<std::uint32_t, VkSampler> samplers_;
    std::array<VkFormat, 3> native16_formats_{};
    Entry fallback_{};
    Entry palette_entry_{};
    bool palette_dirty_ = true;
    const std::uint8_t* vram_ = nullptr;
    std::size_t vram_size_ = 0;
    TextureTransform texture_transform_;
    std::uint32_t palette_[1024]{};
    std::string error_;
};

}  // namespace dream::render::vk
