#include <array>
#include <cstdint>
#include <vector>

#include "dream/render/joined_sprite_atlas.h"
#include "dream/render/sprite_filter.h"

#include "doctest.h"

namespace {

using namespace dream::render;
using Palette = std::array<std::uint32_t, 1024>;

void prepare_stub(const Frame& frame, std::span<const std::uint8_t>,
                  std::span<const std::uint32_t, 1024>, const SpriteCallbacks& callbacks) {
    const std::array<std::uint32_t, 8> pixels{0xff0000ffu, 0xff00ff00u, 0xffff0000u, 0xffffffffu,
                                              0xff0000ffu, 0xff00ff00u, 0xffff0000u, 0xffffffffu};
    const auto result = callbacks.scale(1, 2, 4, pixels);
    if (!result.ready)
        return;
    for (const auto list : {ListType::Opaque, ListType::PunchThrough, ListType::Translucent}) {
        for (const auto& polygon : frame.lists[static_cast<unsigned>(list)]) {
            if (polygon.sprite_group)
                callbacks.bind(polygon.first, 1, {0.0f, 0.0f, 1.0f, 1.0f});
        }
    }
}

unsigned stub_scale(SpriteFilter, unsigned, unsigned, unsigned) noexcept {
    return 1;
}

constexpr SpriteLayout kStubLayout{prepare_stub, stub_scale};

}  // namespace

TEST_CASE("joined sprite atlas keeps assembled canvases and remaps strip UVs") {
    Frame frame;
    frame.sprite_layout = &kStubLayout;
    Polygon polygon{};
    polygon.first = 0;
    polygon.count = 4;
    polygon.sprite_group = 1;
    polygon.pcw = 8;
    frame.vertices = {{0, 0, 1, 0.1f, 0.2f, 0xffffffffu},
                      {0, 16, 1, 0.1f, 0.8f, 0xffffffffu},
                      {8, 0, 1, 0.4f, 0.2f, 0xffffffffu},
                      {8, 16, 1, 0.4f, 0.8f, 0xffffffffu}};
    frame.lists[static_cast<unsigned>(ListType::Translucent)].push_back(polygon);

    JoinedSpriteAtlas atlas;
    Palette palette{};
    atlas.prepare(frame, {}, palette, false);
    CHECK(atlas.size() == 0);

    atlas.prepare(frame, {}, palette, true);
    REQUIRE(atlas.size() == 1);
    REQUIRE(atlas.image_count() == 1);
    CHECK(atlas.image(0).width == 2);
    CHECK(atlas.image(0).height == 4);
    const auto* binding = atlas.find(0);
    REQUIRE(binding);
    CHECK(binding->region.u1 == 1.0f);

    const auto vertices = atlas.vertices(frame);
    REQUIRE(vertices.size() == 4);
    CHECK(vertices[0].u == 0.0f);
    CHECK(vertices[0].v == 0.0f);
    CHECK(vertices[1].u == 0.0f);
    CHECK(vertices[1].v == 1.0f);
    CHECK(vertices[2].u == 1.0f);
    CHECK(vertices[2].v == 0.0f);
    CHECK(vertices[3].u == 1.0f);
    CHECK(vertices[3].v == 1.0f);
    CHECK(frame.vertices[0].u == 0.1f);  // Only the temporary upload copy changed.
    atlas.drop_image(0);
    CHECK(atlas.find(0) == nullptr);
    CHECK(atlas.vertices(frame).data() == frame.vertices.data());
}

TEST_CASE("joined sprite atlas rejects truncated strips and invalid canvases") {
    const auto prepare = [](const Frame&, std::span<const std::uint8_t>,
                            std::span<const std::uint32_t, 1024>, const SpriteCallbacks& cb) {
        const std::array<std::uint32_t, 4> pixels{};
        CHECK_FALSE(cb.scale(1, 0x80000000u, 2, pixels).ready);
        CHECK_FALSE(cb.scale(1, 3, 2, pixels).ready);
        CHECK(cb.scale(2, 2, 2, pixels).ready);
        CHECK(cb.scale(2, 2, 2, pixels).ready);
        cb.bind(0, 1, {});
        cb.bind(4, 2, {});
        cb.bind(5, 2, {});
        cb.bind(0xffffffffu, 2, {});
    };
    const SpriteLayout layout{prepare, stub_scale};
    Frame frame;
    frame.sprite_layout = &layout;
    frame.vertices.resize(8);
    Palette palette{};
    JoinedSpriteAtlas atlas;
    atlas.prepare(frame, {}, palette, true);
    CHECK(atlas.size() == 1);
    CHECK(atlas.image_count() == 1);
    REQUIRE(atlas.find(4) != nullptr);
    CHECK(atlas.vertices(frame).size() == 8);
    atlas.prepare(frame, {}, palette, false);
    CHECK(atlas.size() == 0);
    CHECK(atlas.image_count() == 0);
}
