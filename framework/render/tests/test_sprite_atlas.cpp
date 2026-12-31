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

TEST_CASE("sprite atlas: texture selectors keep unrelated standalone uploads eligible") {
    Frame frame;
    const auto indexed = add_draw(frame, kPal4, 0);
    const auto rgb = add_draw(frame, 1u << 27);
    const auto compressed = add_draw(frame, (1u << 27) | (1u << 30));
    const auto hook = [](const TextureInfo&, std::uint64_t, std::span<u32>) {};
    const auto select = [](const TextureInfo& info) {
        return info.format == PixelFormat::Rgb565 && info.vq;
    };
    SpriteAtlas atlas;
    const auto check = [&](TextureTransform transform, bool indexed_ok, bool native_ok,
                           bool vq_hook) {
        atlas.prepare(frame, {}, Palette{}, transform);
        const auto& a = atlas.entries().at(SpriteAtlas::key(indexed));
        const auto& b = atlas.entries().at(SpriteAtlas::key(rgb));
        const auto& c = atlas.entries().at(SpriteAtlas::key(compressed));
        CHECK(is_gpu_palette_eligible(a.info, a.needs_transform) == indexed_ok);
        CHECK(is_native_16bit_eligible(b.info, b.needs_transform) == native_ok);
        CHECK(c.needs_transform == vq_hook);
        CHECK_FALSE(is_native_16bit_eligible(c.info, c.needs_transform));
    };
    check({}, true, true, false);
    check(hook, false, false, true);  // Unfiltered legacy callback.
    check({hook, select}, true, true, true);
    check({hook, [](const TextureInfo& t) { return t.indexed(); }}, false, true, false);
}

TEST_CASE("sprite atlas: mixed filtering always keeps a shared palette binding in RGBA") {
    SpriteAtlas atlas;
    for (const u32 mode : {1u, 2u, 3u}) {
        for (const bool filtered_first : {false, true}) {
            Frame frame;
            const auto first = add_draw(frame, kPal4, filtered_first ? mode << 13 : 0);
            add_draw(frame, kPal4, filtered_first ? 0 : mode << 13);
            atlas.prepare(frame, {}, Palette{}, {});
            REQUIRE(atlas.entries().size() == 1u);
            CHECK_FALSE(atlas.entries().at(SpriteAtlas::key(first)).use_gpu_palette());
        }
    }
    // The following frame only uses point sampling. A previous filter must
    // neither pin it to RGBA nor select the RGBA cache entry as an index image.
    Frame frame;
    const auto point = add_draw(frame, kPal4, 0);
    atlas.prepare(frame, {}, Palette{}, {});
    const auto& entry = atlas.entries().at(SpriteAtlas::key(point));
    CHECK(entry.use_gpu_palette());
    CHECK(entry.cache_key() != gpu_palette_cache_key(point.tcw, point.tsp, 0));
}

TEST_CASE("sprite atlas: callbacks touch only selected slots and clean slots remain reusable") {
    Frame frame;
    const auto selected = add_draw(frame, kPal4);
    add_draw(frame, kPal4 | 16u);
    std::array<std::uint8_t, 256> vram{};
    Palette palette{};
    palette[0] = 0xff223344u;
    SpriteAtlas atlas;
    unsigned calls = 0;
    const auto hook = [&](const TextureInfo& t, std::uint64_t, std::span<u32> pixels) {
        ++calls;
        CHECK(t.address == 0u);
        pixels.front() = 0xff112233u;
    };
    const auto first_pixel = [&] {
        const auto& e = atlas.entries().at(SpriteAtlas::key(selected));
        return atlas.page(
            e.page)[static_cast<unsigned>(e.tile[1]) * kSide + static_cast<unsigned>(e.tile[0])];
    };
    const TextureTransform selective{hook, [](const TextureInfo& t) { return t.address == 0u; }};
    const TextureTransform excluded{hook, [](const TextureInfo& t) { return t.vq; }};
    atlas.prepare(frame, vram, palette, selective);
    CHECK(calls == 1u);
    CHECK(first_pixel() == 0xff112233u);
    atlas.prepare(frame, vram, palette, excluded);
    CHECK(atlas.page_dirty(0));
    CHECK(first_pixel() == palette[0]);
    atlas.prepare(frame, vram, palette, excluded);
    CHECK_FALSE(atlas.page_dirty(0));
    CHECK(calls == 1u);
}

TEST_CASE("sprite atlas: alternating addresses reuse identical unmodified tiles once each") {
    Frame a, b;
    std::array<std::uint8_t, 6 * 128> vram{};
    Palette palette{};
    palette[0] = 0xff010203u;
    palette[1] = 0xffeeeeeeu;
    for (unsigned i = 0; i < 3; ++i) {
        add_draw(a, kPal4 | (16u * i));
        add_draw(b, kPal4 | (16u * (i + 3)));
    }
    // Two equal tiles and one distinct tile, in a different order.
    vram[0] = vram[5 * 128] = 1;
    SpriteAtlas atlas;
    const auto tile = [&](const Frame& frame, unsigned i) {
        return atlas.entries().at(SpriteAtlas::key(frame.lists[0][i])).tile;
    };
    atlas.prepare(a, vram, palette, {});
    const auto distinct = tile(a, 0);
    atlas.prepare(b, vram, palette, {});
    CHECK_FALSE(atlas.page_dirty(0));
    CHECK(tile(b, 2) == distinct);
    CHECK(tile(b, 0) != tile(b, 1));
    atlas.prepare(a, vram, palette, {});
    CHECK_FALSE(atlas.page_dirty(0));
    palette[1] ^= 1u;
    atlas.prepare(b, vram, palette, {});
    CHECK(atlas.page_dirty(0));
    unsigned calls = 0;
    atlas.prepare(a, vram, palette,
                  [&](const TextureInfo&, std::uint64_t, std::span<u32>) { ++calls; });
    CHECK(calls == 3);
    CHECK(atlas.page_dirty(0));
    atlas.prepare(b, vram, palette, {});
    CHECK(atlas.page_dirty(0));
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
    const auto& reused = atlas.entries().at(key);
    CHECK(reused.page == 0u);
    CHECK(reused.hash != old_hash);
    const auto reused_x = static_cast<unsigned>(reused.tile[0]);
    const auto reused_y = static_cast<unsigned>(reused.tile[1]);
    CHECK(atlas.page(0)[reused_y * kSide + reused_x] == palette[1]);
    atlas.prepare(Frame{}, {}, Palette{}, {});
    CHECK(atlas.page_count() == 0u);
    CHECK(atlas.entries().empty());
}

TEST_CASE("sprite atlas: stable slots keep surviving pages clean and parallel decode matches") {
    Frame frame;
    Palette palette{};
    palette[0] = 0xff000000u;
    palette[1] = 0xff334455u;
    std::vector<std::uint8_t> vram(260 * 128);
    for (unsigned i = 0; i < vram.size(); ++i) vram[i] = static_cast<std::uint8_t>((i * 19u) & 17u);
    // 257 tiles trigger parallel batch decoding (>= 64) across 2 pages.
    for (unsigned i = 0; i < 257; ++i) add_draw(frame, kPal4 | (i * 16));
    SpriteAtlas atlas;
    atlas.prepare(frame, vram, palette, {});
    REQUIRE(atlas.page_count() == 2u);
    CHECK(atlas.page_dirty(0));
    CHECK(atlas.page_dirty(1));

    // Verify decoded pixels match decode_texture for sampled tiles across both pages.
    for (const unsigned idx : {0u, 37u, 127u, 255u, 256u}) {
        const auto& p = frame.lists[0][idx];
        const auto& entry = atlas.entries().at(SpriteAtlas::key(p));
        TextureInfo info;
        REQUIRE(describe_texture(p.tcw, p.tsp, 0, info));
        std::vector<u32> expected;
        REQUIRE(decode_texture(info, vram.data(), vram.size(), palette.data(), expected));
        const auto x0 = static_cast<unsigned>(entry.tile[0]);
        const auto y0 = static_cast<unsigned>(entry.tile[1]);
        for (unsigned y = 0; y < 16; ++y)
            for (unsigned x = 0; x < 16; ++x)
                CHECK(atlas.page(entry.page)[(y0 + y) * kSide + x0 + x] == expected[y * 16 + x]);
    }

    // Record positions of page-0 and page-1 tiles, then replace one page-1 tile with a new tile.
    std::size_t page1_idx = 0;
    while (atlas.entries().at(SpriteAtlas::key(frame.lists[0][page1_idx])).page != 1) ++page1_idx;
    std::vector<std::pair<std::uint64_t, std::array<float, 4>>> page0_tiles;
    for (const auto& p : frame.lists[0]) {
        const auto key = SpriteAtlas::key(p);
        const auto& entry = atlas.entries().at(key);
        if (entry.page == 0)
            page0_tiles.push_back({key, entry.tile});
    }
    const auto old_p1_key = SpriteAtlas::key(frame.lists[0][page1_idx]);
    const auto old_p1_tile = atlas.entries().at(old_p1_key).tile;
    // Change the content too. A pure address swap can reuse a clean slot.
    vram[258u * 128] ^= 1u;
    frame.lists[0][page1_idx].tcw = kPal4 | (258u * 16);
    atlas.prepare(frame, vram, palette, {});
    REQUIRE(atlas.page_count() == 2u);
    CHECK_FALSE(atlas.page_dirty(0));
    CHECK(atlas.page_dirty(1));
    for (const auto& [key, tile] : page0_tiles) {
        CHECK(atlas.entries().at(key).page == 0u);
        CHECK(atlas.entries().at(key).tile == tile);
    }
    const auto new_key = SpriteAtlas::key(frame.lists[0][page1_idx]);
    CHECK(atlas.entries().at(new_key).page == 1u);
    CHECK(atlas.entries().at(new_key).tile == old_p1_tile);
}
