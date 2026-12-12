#include "dream/render/linear_sprite_atlas.h"

#include <algorithm>

#include "dream/render/sprite_filter.h"

namespace dream::render {
namespace {

constexpr unsigned kTile = SpriteAtlas::kTile;
constexpr unsigned kStride = kTile + 2;
constexpr unsigned kSide = LinearSpriteAtlas::kSide;
constexpr unsigned kColumns = kSide / kStride;
constexpr unsigned kSlots = kColumns * kColumns;

constexpr unsigned slot_origin(unsigned slot) {
    return (slot / kColumns * kStride + 1) * kSide + slot % kColumns * kStride + 1;
}

// The sprite assembler orients flipped and rotated source tiles in screen order.
// Only the outer edge of the complete sprite clamps to the last texel.
struct Source {
    unsigned width, height;
    std::span<const std::uint32_t> pixels;

    void copy_tile(const SpriteRegion& region, std::uint32_t* dest) const {
        const unsigned x = static_cast<unsigned>(region.u0 * static_cast<float>(width) + 0.5f);
        const unsigned y = static_cast<unsigned>(region.v0 * static_cast<float>(height) + 0.5f);
        const unsigned left = x ? x - 1 : 0;
        const unsigned right = std::min(x + kTile, width - 1);
        for (unsigned row = 0; row < kStride; ++row) {
            const unsigned sy = std::clamp(y + row, 1u, height) - 1;
            const auto* src = pixels.data() + sy * width;
            dest[0] = src[left];
            std::copy_n(src + x, kTile, dest + 1);
            dest[kStride - 1] = src[right];
            dest += kSide;
        }
    }
};

}  // namespace

void LinearSpriteAtlas::prepare(const Frame& frame, std::span<const std::uint8_t> vram,
                                std::span<const std::uint32_t, 1024> palette, unsigned level) {
    bindings_.clear();
    page_count_ = 0;
    if (!level)
        return;

    Source source{};
    unsigned next_slot = kSlots;
    // The assembler calls bind for all tiles of the current image before releasing
    // its pixels. The GPU samples our copy, never the temporary assembled buffer.
    const auto use_source = [&](std::uint64_t, unsigned width, unsigned height,
                                std::span<const std::uint32_t> pixels) {
        source = {width, height, pixels};
        return SpriteScaleResult{true};
    };
    const auto bind = [&](std::uint32_t first, std::uint64_t, const SpriteRegion& region) {
        // Shader Model 3 has no integer bit operations. Expand a nonempty mask to
        // alpha texels on the same page, so the mask needs no extra texture binding.
        const bool masked = std::ranges::any_of(region.skip_texels, [](auto b) { return b != 0; });
        if (next_slot + (masked ? 2u : 1u) > kSlots) {
            if (++page_count_ > pages_.size())
                pages_.emplace_back(kSide * kSide);
            next_slot = 0;
        }
        auto* page = pages_[page_count_ - 1].data();
        const unsigned origin = slot_origin(next_slot++);
        source.copy_tile(region, page + origin - kSide - 1);
        unsigned mask = 0;
        if (masked) {
            mask = slot_origin(next_slot++);
            for (unsigned i = 0; i < kTile * kTile; ++i)
                page[mask + (i / kTile) * kSide + i % kTile] =
                    (region.skip_texels[i / 32] & (1u << (i % 32))) ? 0xff000000u : 0;
        }
        bindings_.emplace(
            first, Binding{page_count_ - 1,
                           {static_cast<float>(origin % kSide), static_cast<float>(origin / kSide),
                            static_cast<float>(mask), -static_cast<float>(level)}});
    };
    // Unrecognized draws retain their original vertices and ordinary texture binding.
    prepare_sprite_tiles(frame, SpriteFilter::LinearSoftening, vram, palette,
                         {use_source, bind, [](const SpriteFallbackDraw&) {}});
}

std::span<const Vertex> LinearSpriteAtlas::vertices(const Frame& frame) {
    if (bindings_.empty())
        return frame.vertices;
    // The background patch callback can recolour or append geometry after textures
    // are ready. Snapshot that final geometry just before vertex buffer upload.
    vertices_ = frame.vertices;
    for (const auto& [first, binding] : bindings_) {
        for (unsigned i = 0; i < 4; ++i) {
            auto& vertex = vertices_[first + i];
            vertex.u = (i & 2u) ? 1.0f : 0.0f;
            vertex.v = (i & 1u) ? 1.0f : 0.0f;
        }
    }
    return vertices_;
}

}  // namespace dream::render
