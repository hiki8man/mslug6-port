#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

#include "dream/render/linear_sprite_atlas.h"
#include "dream/render/sprite_filter.h"

#include "doctest.h"

namespace {

using namespace dream::render;
using Palette = std::array<std::uint32_t, 1024>;
constexpr auto kSide = LinearSpriteAtlas::kSide;
constexpr unsigned kTransparentBlend = (4u << 29) | (5u << 26) | (2u << 22) | (3u << 6);
constexpr unsigned kPalette4 = 5u << 27;

unsigned add_tile(Frame& frame, unsigned group, float x, unsigned address, float z = 0.1f) {
    Polygon p{};
    p.first = static_cast<unsigned>(frame.vertices.size());
    p.count = 4;
    p.sprite_group = group;
    p.pcw = 8;
    p.tcw = kPalette4 | (address >> 3);
    p.tsp = kTransparentBlend | 9u;
    for (unsigned corner = 0; corner < 4; ++corner) {
        const float u = (corner & 2u) ? 1.0f : 0.0f;
        const float v = (corner & 1u) ? 1.0f : 0.0f;
        frame.vertices.push_back({x + 32 * u, 32 * v, z, u, v, 0xffffffffu});
    }
    frame.lists[static_cast<unsigned>(ListType::Translucent)].push_back(p);
    return p.first;
}

unsigned origin(const LinearSpriteAtlas::Binding& binding) {
    return static_cast<unsigned>(binding.tile[1]) * kSide + static_cast<unsigned>(binding.tile[0]);
}

}  // namespace

TEST_CASE("linear sprite atlas: tags need a registered assembler and scale selector") {
    Frame frame;
    const auto quad = add_tile(frame, 1, 0, 0);
    std::array<std::uint8_t, 128> pixels{};
    const Palette palette{0xff112233u};
    LinearSpriteAtlas atlas;
    atlas.prepare(frame, pixels, palette, 2);
    CHECK_FALSE(atlas.find(quad));

    SpriteLayout layout{kPalette4SpriteLayout.prepare};
    frame.sprite_layout = &layout;
    atlas.prepare(frame, pixels, palette, 2);
    CHECK_FALSE(atlas.find(quad));

    layout.scale = kPalette4SpriteLayout.scale;
    layout.prepare = [](const Frame& f, std::span<const std::uint8_t>,
                        std::span<const std::uint32_t, 1024>, const SpriteCallbacks& callbacks) {
        std::array<std::uint32_t, 256> rgba{};
        rgba.fill(0xffabcdefu);
        const auto& list = f.lists[static_cast<unsigned>(ListType::Translucent)];
        if (callbacks.scale(1, 16, 16, rgba).ready)
            callbacks.bind(list.front().first, 1, {0, 0, 1, 1});
    };
    atlas.prepare(frame, pixels, palette, 2);
    REQUIRE(atlas.find(quad));
    CHECK(atlas.page(0)[origin(*atlas.find(quad))] == 0xffabcdefu);
    frame.clear();
    CHECK_FALSE(frame.sprite_layout);
}

TEST_CASE("linear sprite atlas: neighbours cross seams and only the outer edge clamps") {
    Frame frame;
    frame.sprite_layout = &kPalette4SpriteLayout;
    auto left = add_tile(frame, 1, 0, 0);
    auto right = add_tile(frame, 1, 32, 128);
    std::array<std::uint8_t, 256> pixels{};
    std::fill_n(pixels.begin() + 128, 128, 0x11);
    Palette palette{0xff010203u, 0x80224488u};
    LinearSpriteAtlas atlas;
    atlas.prepare(frame, pixels, palette, 4);
    REQUIRE(atlas.size() == 2);
    REQUIRE(atlas.page_count() == 1);
    REQUIRE(atlas.find(left));
    REQUIRE(atlas.find(right));
    const auto a = origin(*atlas.find(left)), b = origin(*atlas.find(right));
    const auto page = atlas.page(0);
    CHECK(page[a - kSide - 1] == palette[0]);
    CHECK(page[a + 16] == palette[1]);
    CHECK(page[b - 1] == palette[0]);
    CHECK(page[b + 16 * kSide + 16] == palette[1]);
    CHECK(atlas.find(left)->tile[3] == -4.0f);
    CHECK(atlas.find(right)->tile[2] == 0);
}

TEST_CASE(
    "linear sprite atlas: only valid tagged sprites change UVs, disabling restores originals") {
    Frame frame;
    frame.sprite_layout = &kPalette4SpriteLayout;
    // Depth and texture alone cannot distinguish a world sprite from a FIX draw.
    auto actor = add_tile(frame, 1, 0, 0, 1.0f);
    auto hud = add_tile(frame, 0, 32, 0, 1.0f);
    auto map = add_tile(frame, 0, 64, 0);
    auto unreadable = add_tile(frame, 2, 96, 128);
    for (auto& v : frame.vertices) v.u = 1 - v.u;
    std::array<std::uint8_t, 128> pixels{};
    pixels[0] = 0x01;
    Palette palette{0x00ffeedd, 0xff112233};
    LinearSpriteAtlas atlas;
    atlas.prepare(frame, pixels, palette, 2);
    REQUIRE(atlas.size() == 1);
    REQUIRE(atlas.find(actor));
    CHECK_FALSE(atlas.find(hud));
    CHECK_FALSE(atlas.find(map));
    CHECK_FALSE(atlas.find(unreadable));
    CHECK(atlas.find(actor)->tile[3] == -2.0f);
    const auto x = origin(*atlas.find(actor));
    CHECK(atlas.page(0)[x] == 0);
    CHECK(atlas.page(0)[x + 15] == palette[1]);
    // Background patches may alter colours and append vertices after prepare.
    frame.vertices[map].base = 0xff123456;
    frame.vertices.emplace_back().base = 0xffabcdef;
    const auto vertices = atlas.vertices(frame);
    REQUIRE(vertices.size() == frame.vertices.size());
    CHECK(vertices[map].base == 0xff123456u);
    CHECK(vertices.back().base == 0xffabcdefu);
    CHECK(vertices[actor].u == 0);
    CHECK(vertices[hud].u == 1);
    CHECK(frame.vertices[actor].u == 1);
    atlas.prepare(frame, pixels, palette, 0);
    CHECK(atlas.page_count() == 0);
    CHECK(atlas.size() == 0);
    CHECK(atlas.vertices(frame).data() == frame.vertices.data());
}

TEST_CASE("linear sprite atlas: overlapping pieces share colour but keep texel ownership") {
    Frame frame;
    frame.sprite_layout = &kPalette4SpriteLayout;
    auto left = add_tile(frame, 1, 0, 0);
    auto right = add_tile(frame, 2, 0, 128);
    std::array<std::uint8_t, 256> pixels{};
    for (unsigned i = 0; i < 128; ++i) pixels[i < 64 ? i : i + 128] = 0x11;
    Palette palette{0, 0xffabcdefu};
    LinearSpriteAtlas atlas;
    atlas.prepare(frame, pixels, palette, 4);
    REQUIRE(atlas.find(left));
    REQUIRE(atlas.find(right));
    for (const auto first : {left, right}) {
        const auto& binding = *atlas.find(first);
        const auto mask = static_cast<unsigned>(binding.tile[2]);
        REQUIRE(mask != 0);
        const auto page = atlas.page(binding.page);
        const auto o = origin(binding);
        for (unsigned x = 0; x < 16; ++x) {
            CHECK(page[o + x] == palette[1]);
            CHECK((page[mask + x] != 0) == (first == left ? x >= 8 : x < 8));
        }
    }
}

TEST_CASE("linear sprite atlas: page overflow and palette refresh") {
    Frame frame;
    frame.sprite_layout = &kPalette4SpriteLayout;
    for (unsigned i = 0; i < 197; ++i) add_tile(frame, i + 1, static_cast<float>(i) * 32.0f, 0);
    Palette palette{0xff112233u};
    std::array<std::uint8_t, 128> pixels{};
    LinearSpriteAtlas atlas;
    atlas.prepare(frame, pixels, palette, 4);
    REQUIRE(atlas.page_count() == 2);
    CHECK(atlas.size() == 197);
    palette[0] = 0xffabcdefu;
    atlas.prepare(frame, pixels, palette, 2);
    for (std::size_t i = 0; i < frame.vertices.size(); i += 4) {
        const auto* binding = atlas.find(static_cast<std::uint32_t>(i));
        REQUIRE(binding);
        CHECK(atlas.page(binding->page)[origin(*binding)] == palette[0]);
    }
}
