#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "dream/render/sprite_atlas.h"

#include "doctest.h"

namespace {

using namespace dream::render;
using u32 = std::uint32_t;
using Palette = std::array<u32, 1024>;
constexpr u32 kPal4 = 5u << 27;
constexpr u32 k16x16 = (1u << 3) | 1u;
constexpr unsigned kSide = SpriteAtlas::kSide;

Polygon add_draw(Frame& frame, u32 tcw, u32 tsp = k16x16) {
    Polygon p{};
    p.first = static_cast<u32>(frame.vertices.size());
    p.count = 4;
    p.pcw = 8;
    p.tcw = tcw;
    p.tsp = tsp;
    frame.vertices.resize(p.first + p.count);
    frame.vertices.back().u = frame.vertices.back().v = 1.0f;
    frame.lists[0].push_back(p);
    return p;
}

}  // namespace

TEST_CASE("sprite atlas: palette bank, Morton order and pre-transform hash match the decoder") {
    Frame frame;
    const auto p = add_draw(frame, kPal4 | (63u << 21) | 1u);
    add_draw(frame, p.tcw, p.tsp | (1u << 13));  // Same texture, different sampler.
    std::array<std::uint8_t, 8 + 128> vram{};
    for (unsigned i = 0; i < vram.size(); ++i) vram[i] = static_cast<std::uint8_t>(i * 37u);
    Palette palette{};
    for (unsigned i = 0; i < 16; ++i) palette[1008 + i] = 0x11020304u * i;
    TextureInfo info;
    REQUIRE(describe_texture(p.tcw, p.tsp, 0, info));
    std::vector<u32> expected;
    REQUIRE(decode_texture(info, vram.data(), vram.size(), palette.data(), expected));
    const auto hash = texture_content_hash(info, vram.data(), vram.size(), palette.data());
    SpriteAtlas atlas;
    unsigned calls = 0;
    atlas.prepare(frame, vram, palette,
                  [&](const TextureInfo& tile, std::uint64_t source_hash, std::span<u32> pixels) {
                      ++calls;
                      CHECK(tile.palette_base == 1008u);
                      CHECK(source_hash == hash);
                      pixels.back() ^= 0xff000000u;
                  });
    CHECK(calls == 1u);
    REQUIRE(atlas.entries().size() == 1u);
    REQUIRE(atlas.page_count() == 1u);
    const auto& entry = atlas.entries().at(SpriteAtlas::key(p));
    REQUIRE(entry.packed());
    CHECK(entry.hash == hash);
    CHECK(entry.tile[2] == 1.0f / kSide);
    CHECK(entry.tile[3] == 16.0f);
    expected.back() ^= 0xff000000u;
    for (unsigned y = 0; y < 16; ++y)
        for (unsigned x = 0; x < 16; ++x)
            CHECK(atlas.page(0)[y * kSide + x] == expected[y * 16 + x]);
}

TEST_CASE("sprite atlas: skipping a filtered draw preserves a same-key fallback") {
    Frame frame;
    const auto filtered = add_draw(frame, kPal4);
    frame.vertices[filtered.first].u = 2.0f;
    const auto fallback = add_draw(frame, kPal4);
    const auto key = SpriteAtlas::key(fallback);
    std::array<std::uint8_t, 128> vram{};
    SpriteAtlas atlas;
    atlas.prepare(frame, vram, Palette{}, {},
                  [&](const Polygon& p) { return p.first == filtered.first; });
    CHECK(atlas.entries().at(key).packed());
    atlas.prepare(frame, vram, Palette{}, {});
    CHECK(atlas.entries().at(key).tiled);
    CHECK_FALSE(atlas.entries().at(key).packed());
    CHECK(atlas.page_count() == 0u);
    atlas.prepare(frame, vram, Palette{}, {}, [](const Polygon&) { return true; });
    CHECK(atlas.entries().empty());
}

TEST_CASE("sprite atlas: standalone and invalid textures do not allocate pages") {
    Frame frame;
    add_draw(frame, 1u << 27);            // RGB565
    add_draw(frame, kPal4, 0);            // 8x8
    add_draw(frame, kPal4 | (1u << 31));  // Mipmapped
    add_draw(frame, kPal4 | 49u);         // Last eight bytes outside VRAM
    frame.lists[0].emplace_back();        // Untextured
    SpriteAtlas atlas;
    atlas.prepare(frame, std::array<std::uint8_t, 512>{}, Palette{}, {});
    CHECK(atlas.entries().size() == 4u);
    CHECK(atlas.page_count() == 0u);
    for (const auto& item : atlas.entries()) CHECK_FALSE(item.second.packed());
}

TEST_CASE("sprite atlas: persistent keys track frame pitch only for stride textures") {
    Frame frame;
    constexpr u32 scan = (1u << 27) | (1u << 26);
    const auto strided = add_draw(frame, scan | (1u << 25));
    frame.vertices[strided.first].u = 2.0f;  // Tiled textures also use the frame pitch.
    const auto plain = add_draw(frame, scan);
    const auto indexed = add_draw(frame, kPal4 | (63u << 21));
    std::array<std::uint8_t, 128> vram{};
    SpriteAtlas atlas;
    const auto entry = [&](const Polygon& p) -> const auto& {
        return atlas.entries().at(SpriteAtlas::key(p));
    };
    frame.texture_stride = 320;
    atlas.prepare(frame, vram, Palette{}, {});
    REQUIRE(entry(strided).valid);
    CHECK(entry(strided).tiled);
    CHECK(entry(strided).info.width == 16u);
    CHECK(entry(strided).info.stride == 320u);
    CHECK(entry(indexed).packed());
    const auto key = entry(strided).cache_key();
    CHECK((key & 0x40u) == 0);  // Reserved for the Vulkan sampler.
    const auto plain_key = entry(plain).cache_key();
    const auto indexed_key = entry(indexed).cache_key();

    frame.texture_stride = 640;
    atlas.prepare(frame, vram, Palette{}, {});
    CHECK(entry(strided).info.stride == 640u);
    CHECK(entry(strided).cache_key() != key);
    CHECK(entry(plain).cache_key() == plain_key);
    CHECK(entry(indexed).cache_key() == indexed_key);
    CHECK(entry(indexed).packed());
    frame.clear();
    CHECK(frame.texture_stride == 0);
}

TEST_CASE("sprite atlas: 257 tiles cross the page boundary and update on reuse") {
    Frame frame;
    Palette palette{};
    palette[0] = 0xff000000u;
    palette[1] = 0xff112233u;
    std::vector<std::uint8_t> vram(257 * 128);
    for (unsigned i = 0; i < 257; ++i) add_draw(frame, kPal4 | (i * 16));
    SpriteAtlas atlas;
    atlas.prepare(frame, vram, palette, {});
    REQUIRE(atlas.page_count() == 2u);
    std::array<bool, 257> used{};
    for (const auto& p : frame.lists[0]) {
        const auto& entry = atlas.entries().at(SpriteAtlas::key(p));
        REQUIRE(entry.packed());
        const auto x = static_cast<unsigned>(entry.tile[0]);
        const auto y = static_cast<unsigned>(entry.tile[1]);
        REQUIRE(x <= kSide - 16);
        REQUIRE(y <= kSide - 16);
        const auto slot = entry.page * 256 + (y / 16) * 16 + x / 16;
        REQUIRE(slot < used.size());
        CHECK_FALSE(used[slot]);
        used[slot] = true;
        CHECK(atlas.page(entry.page)[(y + 15) * kSide + x + 15] == palette[0]);
    }
    const auto key = SpriteAtlas::key(frame.lists[0].front());
    const auto old_hash = atlas.entries().at(key).hash;
    frame.lists[0].resize(1);
    vram[0] = 1;
    atlas.prepare(frame, vram, palette, {});
    REQUIRE(atlas.page_count() == 1u);
    CHECK(atlas.entries().at(key).hash != old_hash);
    CHECK(atlas.page(0).front() == palette[1]);
    atlas.prepare(Frame{}, {}, Palette{}, {});
    CHECK(atlas.page_count() == 0u);
    CHECK(atlas.entries().empty());
}
