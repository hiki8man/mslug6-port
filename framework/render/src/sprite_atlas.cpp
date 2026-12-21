#include "dream/render/sprite_atlas.h"

#include <algorithm>

namespace dream::render {
namespace {

constexpr unsigned kTile = SpriteAtlas::kTile;
constexpr unsigned kColumns = SpriteAtlas::kSide / kTile;
constexpr unsigned kCapacity = kColumns * kColumns;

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

}  // namespace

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
            // Even one repeating use needs a standalone texture with hardware wrap.
            entry.tiled = entry.tiled || polygon_tiles(frame, p);
        }

    std::array<std::uint32_t, kTile * kTile> pixels;
    std::size_t count = 0;
    for (auto& [id, entry] : entries_) {
        auto& info = entry.info;
        entry.valid = describe_texture(entry.tcw, entry.tsp, frame.texture_stride, info);
        if (!entry.valid || entry.tiled || info.width != kTile || info.height != kTile ||
            info.format != PixelFormat::Palette4 || !info.twiddled || info.vq || info.mipmapped ||
            static_cast<std::size_t>(info.address) + pixels.size() / 2 > vram.size())
            continue;

        decode_tile(vram.data() + info.address, palette.data() + info.palette_base, pixels);
        entry.hash = texture_content_hash(info, vram.data(), vram.size(), palette.data());
        if (transform)
            transform(info, entry.hash, pixels);

        entry.page = count / kCapacity;
        const auto slot = static_cast<unsigned>(count % kCapacity);
        if (entry.page == pages_.size())
            pages_.emplace_back(kSide * kSide);
        const auto x = slot % kColumns * kTile;
        const auto y = slot / kColumns * kTile;
        auto* dest = pages_[entry.page].data() + y * kSide + x;
        for (unsigned row = 0; row < kTile; ++row)
            std::copy_n(pixels.data() + row * kTile, kTile, dest + row * kSide);
        entry.tile = {static_cast<float>(x), static_cast<float>(y), 1.0f / kSide, kTile};
        page_count_ = entry.page + 1;
        ++count;
    }
}

}  // namespace dream::render
