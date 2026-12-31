#include <cstdint>
#include <vector>

#include "dream/render/display_list.h"
#include "dream/render/texture.h"

#include "doctest.h"
#include "game/patches/registry.h"

namespace dream::mslug6::patches {
namespace {

constexpr std::uint64_t kSkyTile = 0x8e700d60ac5d81acull;  // 0204, entry 112

render::TextureInfo sky_texture() {
    render::TextureInfo texture{};
    texture.width = texture.height = 256;
    texture.format = render::PixelFormat::Rgb565;
    texture.vq = true;
    return texture;
}

TEST_CASE("stage 2 sky: cache hash must stay in sync with the tile signatures") {
    // A change here requires regenerating the game's content signatures.
    const auto texture = sky_texture();
    std::vector<std::uint8_t> bytes(texture.size_bytes());
    for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<std::uint8_t>(i);
    CHECK(render::texture_content_hash(texture, bytes.data(), bytes.size(), nullptr) ==
          0x71dae036f9bd221bull);
}

TEST_CASE("stage 2 sky: repair only flat borders of matching tiles") {
    auto patch = make_stage_2_boss_sky_patch();
    const boot::PatchOptions game{"mslug6", true, false};
    const auto texture = sky_texture();
    constexpr auto sky = 0xff6b4d31u;
    constexpr auto dark = 0xff634929u;
    std::vector<std::uint32_t> pixels(256 * 256, sky);
    pixels[10] = pixels[11] = pixels[11 + 512] = pixels[1000] = dark;

    patch->configure(0, game);
    patch->on_texture_decoded(texture, kSkyTile, pixels);
    CHECK(pixels[10] == dark);
    REQUIRE(patch->configure(1, game));
    patch->on_texture_decoded(texture, kSkyTile ^ 1, pixels);
    CHECK(pixels[10] == dark);
    patch->on_texture_decoded(texture, kSkyTile, pixels);
    CHECK(pixels[10] == sky);
    CHECK(pixels[11] == dark);
    CHECK(pixels[1000] == dark);
}

TEST_CASE("stage 2 sky: match the DIP and submitted colour before changing the backdrop") {
    auto patch = make_stage_2_boss_sky_patch();
    REQUIRE(patch->configure(1, {"mslug6", true, false}));
    render::Frame frame{};
    frame.vertices.resize(8);
    render::Polygon background{};
    background.pcw = 2;
    background.tsp = 0x208004c0;
    background.count = 4;
    auto& tile = frame.lists[static_cast<unsigned>(render::ListType::Translucent)].emplace_back();
    tile.first = 4;
    tile.count = 4;
    tile.pcw = 0x828c000a;
    tile.tsp = 0x949184ed;
    const auto check = [&](std::uint32_t dip, std::uint32_t modulation, std::uint64_t hash,
                           std::uint32_t expected) {
        for (unsigned i = 0; i < 4; ++i) {
            frame.vertices[i].base = 0x80203850;
            frame.vertices[4 + i].base = modulation;
        }
        patch->on_render_background(
            dip, frame, background, [hash](const render::Polygon&) { return hash; }, false);
        for (unsigned i = 0; i < 4; ++i) CHECK(frame.vertices[i].base == expected);
    };
    check(0xffffffff, 0xffffffff, kSkyTile, 0x80314d6b);
    check(0xffc0c0c0, 0xffc0c0c0, kSkyTile, 0x80253a51);
    check(0xffffffff, 0xffc0c0c0, kSkyTile, 0x80203850);
    check(0xffffffff, 0xffffffff, kSkyTile ^ 1, 0x80203850);
}

}  // namespace
}  // namespace dream::mslug6::patches
