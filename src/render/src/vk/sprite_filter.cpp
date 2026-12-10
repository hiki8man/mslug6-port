#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "dream/render/tsp.h"
#include "dream/render/vk/renderer.h"

namespace dream::render::vk {
namespace {

constexpr int kTile = 16;
constexpr int kMaxTilesPerSide = 32;

struct XY {
    float x, y;
    XY operator-(XY other) const { return {x - other.x, y - other.y}; }
};

float cross(XY a, XY b) {
    return a.x * b.y - a.y * b.x;
}

bool near(float a, float b) {
    return std::abs(a - b) < 0.002f;
}

struct Tile {
    const Polygon* poly;
    TextureInfo texture;
    unsigned source_x, source_y;
    // Maps the quad's local x and y to the atlas's u and v axes, with flips.
    unsigned origin_u, origin_v;
    int step_ux, step_uy, step_vx, step_vy;
    int column = 0, row = 0;
};

struct Part {
    XY origin, x, y;
    bool opaque;
    std::vector<Tile> tiles;
    int left = 0, top = 0, right = 0, bottom = 0;

    bool append(Tile tile, XY at, XY vx, XY vy, bool force_opaque) {
        if (opaque != force_opaque || !near(x.x, vx.x) || !near(x.y, vx.y) || !near(y.x, vy.x) ||
            !near(y.y, vy.y))
            return false;
        const float area = cross(x, y);
        const float col = cross(at - origin, y) / area;
        const float row = cross(x, at - origin) / area;
        if (!(std::abs(col) < kMaxTilesPerSide && std::abs(row) < kMaxTilesPerSide))
            return false;
        tile.column = static_cast<int>(std::round(col));
        tile.row = static_cast<int>(std::round(row));
        if (!near(col, static_cast<float>(tile.column)) || !near(row, static_cast<float>(tile.row)))
            return false;
        const int l = std::min(left, tile.column), r = std::max(right, tile.column);
        const int t = std::min(top, tile.row), b = std::max(bottom, tile.row);
        if (r - l >= kMaxTilesPerSide || b - t >= kMaxTilesPerSide ||
            std::ranges::any_of(tiles, [&](const Tile& other) {
                return other.column == tile.column && other.row == tile.row;
            }))
            return false;
        left = l;
        right = r;
        top = t;
        bottom = b;
        tiles.push_back(tile);
        return true;
    }
};

// The game's quads either span a standalone 16x16 texture or fetch a 16x16
// tile of a palette atlas. The atlas UVs are inset by a quarter texel at each end.
bool describe_tile(const Frame& frame, const Polygon& poly, Tile& tile) {
    if (poly.count != 4 || !describe_texture(poly.tcw, poly.tsp, 0, tile.texture) ||
        tile.texture.format != PixelFormat::Palette4 || tile.texture.vq || tile.texture.mipmapped)
        return false;
    const auto* v = frame.vertices.data() + poly.first;
    const float w = static_cast<float>(tile.texture.width);
    const float h = static_cast<float>(tile.texture.height);
    const auto [u0, u1] = std::minmax({v[0].u * w, v[1].u * w, v[2].u * w, v[3].u * w});
    const auto [v0, v1] = std::minmax({v[0].v * h, v[1].v * h, v[2].v * h, v[3].v * h});
    const auto tile_span = [](float span) { return near(span, 16.0f) || near(span, 15.5f); };
    if (!(u0 >= 0.0f && v0 >= 0.0f && u1 <= w && v1 <= h && tile_span(u1 - u0) &&
          tile_span(v1 - v0)))
        return false;
    tile.source_x = static_cast<unsigned>(u0);
    tile.source_y = static_cast<unsigned>(v0);
    const auto step = [](float d) { return std::abs(d) < 0.002f ? 0 : (d < 0.0f ? -1 : 1); };
    const float ux = (v[2].u - v[0].u) * w, uy = (v[1].u - v[0].u) * w;
    const float vx = (v[2].v - v[0].v) * h, vy = (v[1].v - v[0].v) * h;
    if (!near(v[3].u * w, v[0].u * w + ux + uy) || !near(v[3].v * h, v[0].v * h + vx + vy))
        return false;
    if (!((tile_span(std::abs(ux)) && tile_span(std::abs(vy)) && near(uy, 0) && near(vx, 0)) ||
          (tile_span(std::abs(uy)) && tile_span(std::abs(vx)) && near(ux, 0) && near(vy, 0))))
        return false;
    tile.step_ux = step(ux);
    tile.step_uy = step(uy);
    tile.step_vx = step(vx);
    tile.step_vy = step(vy);
    tile.origin_u = (tile.step_ux < 0 || tile.step_uy < 0) ? kTile - 1 : 0;
    tile.origin_v = (tile.step_vx < 0 || tile.step_vy < 0) ? kTile - 1 : 0;
    tile.poly = &poly;
    return true;
}

}  // namespace

void Renderer::prepare_sprites(VkCommandBuffer upload, const Frame& frame) {
    using Fallback = TextureCache::SpriteFallback;
    const auto record_fallback = [&](const Polygon& p, Fallback reason, std::size_t bytes = 0) {
        sprite_fallbacks_.push_back({p.first, p.sprite_group, p.tcw, reason, bytes});
    };
    std::unordered_map<std::uint32_t, std::vector<Part>> groups;
    const auto& translucent = frame.lists[static_cast<unsigned>(ListType::Translucent)];
    for (const Polygon& p : translucent) {
        if (!p.sprite_group)
            continue;
        Tile tile{};
        if (!describe_tile(frame, p, tile)) {
            record_fallback(p, Fallback::TileLayout);
            continue;
        }
        const auto* v = frame.vertices.data() + p.first;
        const XY origin{v[0].x, v[0].y};
        const XY x = XY{v[2].x, v[2].y} - origin;
        const XY y = XY{v[1].x, v[1].y} - origin;
        if (!(std::abs(cross(x, y)) > 0.01f && near(v[3].x, origin.x + x.x + y.x) &&
              near(v[3].y, origin.y + x.y + y.y))) {
            record_fallback(p, Fallback::QuadGeometry);
            continue;
        }
        const bool opaque = tsp_ignore_texture_alpha(p.tsp) != 0;
        auto& parts = groups[p.sprite_group];
        if (std::ranges::any_of(
                parts, [&](Part& part) { return part.append(tile, origin, x, y, opaque); }))
            continue;
        parts.push_back({origin, x, y, opaque, {tile}});
    }

    std::vector<std::uint32_t> pixels;
    std::array<std::uint32_t, kTile * kTile> decoded{};
    for (const auto& [id, parts] : groups)
        for (const auto& part : parts) {
            const auto width = static_cast<unsigned>(part.right - part.left + 1) * kTile;
            const auto height = static_cast<unsigned>(part.bottom - part.top + 1) * kTile;
            pixels.assign(static_cast<std::size_t>(width) * height, 0);
            bool valid = true;
            const float inv_width = 1.0f / static_cast<float>(width);
            const float inv_height = 1.0f / static_cast<float>(height);
            for (const auto& tile : part.tiles) {
                if (!textures_.read_sprite_tile(tile.texture, tile.source_x, tile.source_y,
                                                decoded)) {
                    valid = false;
                    break;
                }
                const auto offset =
                    (tile.row - part.top) * kTile * width + (tile.column - part.left) * kTile;
                for (int y = 0; y < kTile; ++y)
                    for (int x = 0; x < kTile; ++x) {
                        const auto u =
                            static_cast<int>(tile.origin_u) + x * tile.step_ux + y * tile.step_uy;
                        const auto v =
                            static_cast<int>(tile.origin_v) + x * tile.step_vx + y * tile.step_vy;
                        const auto rgba = decoded[v * kTile + u];
                        pixels[offset + y * width + x] =
                            part.opaque ? rgba | 0xff000000u : (rgba >> 24 ? rgba : 0u);
                    }
            }
            if (!valid) {
                for (const auto& tile : part.tiles)
                    record_fallback(*tile.poly, Fallback::TileRead);
                continue;
            }
            // Hash source pixels, including the decoded palette. Object positions, camera
            // zoom and temporary VRAM addresses do not invalidate a filtered sprite.
            std::uint64_t key = (std::uint64_t{width} << 32) | height;
            for (std::size_t i = 0; i < pixels.size(); i += 2) {
                std::uint64_t pair;
                std::memcpy(&pair, pixels.data() + i, sizeof pair);
                key = (key ^ pair) * 1099511628211ull;
            }
            auto set = textures_.find_scaled_sprite(key);
            if (!set) {
                const auto result = textures_.scale_sprite(upload, key, width, height, pixels);
                if (!result.set) {
                    for (const auto& tile : part.tiles)
                        record_fallback(*tile.poly, result.fallback, result.requested_bytes);
                    continue;
                }
                set = result.set;
            }
            for (const auto& tile : part.tiles) {
                const float x = static_cast<float>((tile.column - part.left) * kTile);
                const float y = static_cast<float>((tile.row - part.top) * kTile);
                frame_sprites_.emplace(
                    tile.poly->first,
                    SpriteBinding{set, x * inv_width, y * inv_height, (x + kTile) * inv_width,
                                  (y + kTile) * inv_height});
            }
        }
}

}  // namespace dream::render::vk
