#include <array>
#include <cstdint>
#include <vector>

#include "dream/render/dx11/strip_batch.h"

#include "doctest.h"

namespace {

using namespace dream::render;
using namespace dream::render::dx11;

constexpr auto plain = [](const Polygon&) { return StripBinding{}; };

TEST_CASE("DX11 batching respects game defaults and explicit environment overrides") {
    constexpr RenderProfile legacy{};
    CHECK(legacy.submission == Submission::TA);
    CHECK(legacy.batching == BatchMode::Off);
    for (auto fallback : {BatchMode::Off, BatchMode::Strict, BatchMode::Atlas}) {
        CHECK(batch_mode(fallback, nullptr) == fallback);
        CHECK(batch_mode(fallback, "off") == BatchMode::Off);
        CHECK(batch_mode(fallback, "strict") == BatchMode::Strict);
        CHECK(batch_mode(fallback, "atlas") == BatchMode::Atlas);
        CHECK_FALSE(batch_mode(fallback, "").has_value());
        CHECK_FALSE(batch_mode(fallback, "auto").has_value());
    }
}

TEST_CASE("DX11 strips keep sorted draw order and restart odd and even strips") {
    const Polygon a{0, 5}, b{5, 4}, c{9, 3}, d{12, 7}, e{19, 3}, f{22, 3};
    const DrawItem items[] = {{&b, 0, false, false}, {&a, 0, false, true}, {&c, 0, false, true},
                              {&e, 1, true, false},  {&d, 2, true, false}, {&f, 3, true, false}};
    StripBatch out;
    out.plan(items, 25, BatchMode::Strict, plain);
    REQUIRE(out.runs.size() == 2);
    CHECK(out.runs[0].begin == 1);
    CHECK(out.runs[0].end == 3);
    CHECK(out.runs[0].start == 0);
    CHECK(out.runs[0].count == 9);
    CHECK(out.runs[1].begin == 3);
    CHECK(out.runs[1].end == 6);
    CHECK(out.runs[1].start == 9);
    CHECK(out.runs[1].count == 15);
    const std::vector<std::uint32_t> expected{0,   1,  2,  3,  4,  ~0u, 9,  10, 11,  19, 20, 21,
                                              ~0u, 12, 13, 14, 15, 16,  17, 18, ~0u, 22, 23, 24};
    CHECK(out.indices == expected);
    CHECK(out.origins.empty());
    out.plan(items, 25, BatchMode::Off, plain);
    CHECK(out.runs.empty());
    CHECK(out.indices.empty());
}

TEST_CASE("DX11 strict batches respect material, secondary volume and clip boundaries") {
    const Polygon a{0, 4};
    Polygon b{4, 4};
    const DrawItem items[] = {{&a, 0, false, false}, {&b, 0, false, false}};
    StripBatch out;
    const auto change = [&](auto field) {
        b.*field = 1;
        out.plan(items, 8, BatchMode::Strict, plain);
        CHECK(out.runs.empty());
        b.*field = a.*field;
    };
    change(&Polygon::pcw);
    change(&Polygon::isp);
    change(&Polygon::tsp);
    change(&Polygon::tcw);
    change(&Polygon::tsp1);
    change(&Polygon::tcw1);
    change(&Polygon::tile_clip);
    change(&Polygon::clip_x0);
    change(&Polygon::clip_y0);
    change(&Polygon::clip_x1);
    change(&Polygon::clip_y1);
    out.plan(items, 8, BatchMode::Strict, plain);
    REQUIRE(out.runs.size() == 1);
    CHECK_FALSE(out.runs[0].per_vertex_tile);
}

TEST_CASE("DX11 atlas batches backfill the first tile, isolate pages and clear reused origins") {
    Polygon polygons[6]{};
    DrawItem items[6]{};
    for (unsigned i = 0; i < 6; ++i) {
        polygons[i] = {4 * i, 4, 8};
        items[i] = {&polygons[i], 0, true, false};
    }
    // First run A A B A, then a second page and a standalone texture.
    polygons[2].tcw = 1;
    polygons[4].tcw = 2;
    polygons[5].tcw = 3;
    const int pages[2]{};
    const auto lookup = [&](const Polygon& p) -> StripBinding {
        if (p.tcw == 3)
            return {};
        return {&pages[p.tcw / 2], p.tcw == 1 ? TileOrigin{240, 32} : TileOrigin{16, 128}};
    };
    StripBatch out;
    out.plan(items, 24, BatchMode::Strict, lookup);
    REQUIRE(out.runs.size() == 1);
    CHECK(out.runs.front().end == 2);
    CHECK(out.origins.empty());
    out.plan(items, 24, BatchMode::Atlas, lookup);
    REQUIRE(out.runs.size() == 1);
    CHECK(out.runs.front().end == 4);
    CHECK(out.runs.front().per_vertex_tile);
    REQUIRE(out.origins.size() == 24);
    for (unsigned i = 0; i < 24; ++i) {
        const bool b = i >= 8 && i < 12;
        CHECK(out.origins[i].x == (i >= 16 ? 0 : b ? 240 : 16));
        CHECK(out.origins[i].y == (i >= 16 ? 0 : b ? 32 : 128));
    }
    polygons[0].tcw = 3;
    out.plan(items, 24, BatchMode::Atlas, lookup);
    REQUIRE(out.origins.size() == 24);
    CHECK(out.origins[0].x == 0);
    CHECK(out.origins[3].y == 0);
    out.plan(items, 23, BatchMode::Atlas, lookup);
    CHECK(out.indices.empty());
    CHECK(out.origins.empty());
    CHECK(out.runs.empty());
}

TEST_CASE("DX11 a filtered strip breaks runs even with identical material on both sides") {
    const Polygon a{0, 4}, b{4, 4}, c{8, 4};
    const DrawItem items[] = {{&a, 0, true, false}, {&b, 0, true, false}, {&c, 0, true, false}};
    StripBatch out;
    for (auto mode : {BatchMode::Strict, BatchMode::Atlas}) {
        out.plan(items, 12, mode,
                 [](const Polygon& p) { return StripBinding{nullptr, {}, p.first == 4}; });
        CHECK(out.runs.empty());
        CHECK(out.indices.empty());
    }
}

}  // namespace
