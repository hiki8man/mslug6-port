#include "dream/render/sprite_filter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <optional>
#include <unordered_map>
#include <utility>

#include "dream/render/presentation.h"
#include "dream/render/texture.h"
#include "dream/render/tsp.h"

namespace dream::render {
namespace {

constexpr int kTile = 16;
constexpr int kMaxTilesPerSide = 32;

struct XY {
    float x, y;
    XY operator-(XY other) const { return {x - other.x, y - other.y}; }
    XY operator+(XY other) const { return {x + other.x, y + other.y}; }
    XY operator*(float scale) const { return {x * scale, y * scale}; }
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
    std::vector<std::uint32_t> pixels{};
    bool joined = false;

    int width() const { return (right - left + 1) * kTile; }
    int height() const { return (bottom - top + 1) * kTile; }

    bool same_basis(XY vx, XY vy) const {
        return near(x.x, vx.x) && near(x.y, vx.y) && near(y.x, vy.x) && near(y.y, vy.y);
    }

    XY top_left() const {
        return origin + x * static_cast<float>(left) + y * static_cast<float>(top);
    }

    std::uint32_t pixel(int col, int row) const {
        if (col < 0 || row < 0 || col >= width() || row >= height())
            return 0;
        return pixels[static_cast<std::size_t>(row * width() + col)];
    }

    bool append(Tile tile, XY at, XY vx, XY vy, bool force_opaque) {
        if (opaque != force_opaque || !same_basis(vx, vy))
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

struct Bounds {
    float left, top, right, bottom;

    bool overlaps(Bounds other) const {
        return left < other.right && top < other.bottom && right > other.left && bottom > other.top;
    }
};

Bounds screen_bounds(std::span<const Vertex> vertices) {
    Bounds bounds{vertices[0].x, vertices[0].y, vertices[0].x, vertices[0].y};
    for (const auto& v : vertices) {
        bounds.left = std::min(bounds.left, v.x);
        bounds.top = std::min(bounds.top, v.y);
        bounds.right = std::max(bounds.right, v.x);
        bounds.bottom = std::max(bounds.bottom, v.y);
    }
    return bounds;
}

struct JoinCandidate {
    Part* part;
    Bounds bounds;
};

std::optional<JoinCandidate> join_candidate(Part& part, const Frame& frame) {
    const auto& state = *part.tiles.front().poly;
    // The shared image represents one straight-alpha surface. Vertex tint, fog
    // and non-binary sources can depend on which original draw supplies a pixel.
    if (part.opaque || tsp_src_instr(state.tsp) != 4 || tsp_dst_instr(state.tsp) != 5 ||
        tsp_shading_instruction(state.tsp) != 3 || tsp_fog_control(state.tsp) != 2 ||
        (state.pcw & 4u) != 0)
        return {};

    JoinCandidate candidate{&part,
                            screen_bounds(std::span(frame.vertices).subspan(state.first, 4))};
    for (const auto& tile : part.tiles) {
        const auto& poly = *tile.poly;
        if (poly.pcw != state.pcw || poly.isp != state.isp || poly.tile_clip >= 2 ||
            (poly.tsp & ~63u) != (state.tsp & ~63u) ||
            tile.texture.palette_base != part.tiles.front().texture.palette_base)
            return {};
        const auto vertices = std::span(frame.vertices).subspan(poly.first, 4);
        const float depth = vertices.front().z;
        if (std::ranges::any_of(
                vertices, [=](const Vertex& v) { return v.base != 0xffffffffu || v.z != depth; }))
            return {};
        const auto bounds = screen_bounds(vertices);
        candidate.bounds = {std::min(candidate.bounds.left, bounds.left),
                            std::min(candidate.bounds.top, bounds.top),
                            std::max(candidate.bounds.right, bounds.right),
                            std::max(candidate.bounds.bottom, bounds.bottom)};
    }
    if (std::ranges::any_of(part.pixels, [](std::uint32_t rgba) {
            const auto alpha = rgba >> 24;
            return alpha != 0 && alpha != 255;
        }))
        return {};
    return candidate;
}

std::optional<std::pair<int, int>> find_join(const Part& first, const Part& second) {
    if (!first.same_basis(second.x, second.y) ||
        first.tiles.front().texture.palette_base != second.tiles.front().texture.palette_base)
        return {};
    const auto& a = *first.tiles.front().poly;
    const auto& b = *second.tiles.front().poly;
    if (a.pcw != b.pcw || a.isp != b.isp || (a.tsp & ~63u) != (b.tsp & ~63u))
        return {};

    const XY delta = second.top_left() - first.top_left();
    const float texels = kTile / cross(first.x, first.y);
    const float x = cross(delta, first.y) * texels;
    const float y = cross(first.x, delta) * texels;
    if (!(x > -static_cast<float>(second.width()) && x < static_cast<float>(first.width()) &&
          y > -static_cast<float>(second.height()) && y < static_cast<float>(first.height())))
        return {};
    const int dx = static_cast<int>(std::round(x)), dy = static_cast<int>(std::round(y));
    constexpr int half = kTile / 2;
    // Limit joins to whole-tile and single-axis half-tile layout.
    if (!near(x, static_cast<float>(dx)) || !near(y, static_cast<float>(dy)))
        return {};
    if (dx % half || dy % half || (dx % kTile && dy % kTile))
        return {};
    const int right = std::min(first.width(), dx + second.width());
    const int bottom = std::min(first.height(), dy + second.height());
    const auto second_pixel = [&](int col, int row) { return second.pixel(col - dx, row - dy); };
    const auto interior = [&](int col, int row) {
        for (int neighbor_row = row - 1; neighbor_row <= row + 1; ++neighbor_row)
            for (int neighbor_col = col - 1; neighbor_col <= col + 1; ++neighbor_col)
                if (!first.pixel(neighbor_col, neighbor_row) &&
                    !second_pixel(neighbor_col, neighbor_row))
                    return false;
        return true;
    };
    bool joins = false;
    for (int row = std::max(0, dy); row < bottom; ++row) {
        for (int col = std::max(0, dx); col < right; ++col) {
            const auto p = first.pixel(col, row), q = second_pixel(col, row);
            if (p && q)
                return {};
            // Look for continuous colour across a covered join, so two independent
            // silhouettes that merely touch don't get treated as one surface.
            if (p && !joins)
                joins = (p == second_pixel(col - 1, row) || p == second_pixel(col + 1, row) ||
                         p == second_pixel(col, row - 1) || p == second_pixel(col, row + 1)) &&
                        interior(col, row);
        }
    }
    if (!joins)
        return {};
    return std::pair{dx, dy};
}

// Quads either span a standalone 16x16 texture or fetch a 16x16
// tile of a palette atlas. The atlas UVs are inset by a quarter texel at each end.
bool describe_tile(const Frame& frame, const Polygon& poly, Tile& tile) {
    if (poly.count != 4 || !(poly.pcw & 8u) || poly.first > frame.vertices.size() ||
        frame.vertices.size() - poly.first < 4 ||
        !describe_texture(poly.tcw, poly.tsp, frame.texture_stride, tile.texture) ||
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

bool read_sprite_tile(const TextureInfo& info, unsigned x, unsigned y,
                      std::span<std::uint32_t, 256> pixels, std::span<const std::uint8_t> vram,
                      std::span<const std::uint32_t, 1024> palette) {
    if (vram.empty() || info.format != PixelFormat::Palette4 || info.vq || info.mipmapped ||
        x % 16 != 0 || y % 16 != 0 || x + 16 > info.width || y + 16 > info.height ||
        static_cast<std::size_t>(info.address) + info.size_bytes() > vram.size())
        return false;
    // An aligned 16x16 block in a twiddled atlas uses the same low Morton bits
    // as a standalone tile. Compute the tile base once instead of once per texel.
    static const auto offsets = [] {
        std::array<unsigned, 256> result{};
        for (unsigned i = 0; i < result.size(); ++i)
            result[i] = twiddle_index(i % 16, i / 16, 16, 16);
        return result;
    }();
    const auto* source = vram.data() + info.address;
    if (info.twiddled)
        source += twiddle_index(x, y, info.width, info.height) / 2;
    for (unsigned i = 0; i < pixels.size(); ++i) {
        const auto offset = info.twiddled ? offsets[i] : (y + i / 16) * info.width + x + i % 16;
        const auto index = (source[offset / 2] >> ((offset & 1u) * 4u)) & 15u;
        pixels[i] = palette[info.palette_base + index];
    }
    return true;
}

void prepare_palette4_tiles(const Frame& frame, std::span<const std::uint8_t> vram,
                            std::span<const std::uint32_t, 1024> palette,
                            const SpriteCallbacks& callbacks) {
    using Fallback = SpriteFallback;
    const auto record_fallback = [&](const Polygon& p, Fallback reason, std::size_t bytes = 0) {
        callbacks.fallback({p.first, p.sprite_group, p.tcw, reason, bytes});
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

    std::vector<Part*> decoded_parts;
    std::vector<JoinCandidate> candidates;
    std::array<std::uint32_t, kTile * kTile> decoded{};
    for (auto& [id, parts] : groups)
        for (auto& part : parts) {
            const auto width = static_cast<unsigned>(part.width());
            part.pixels.resize(static_cast<std::size_t>(width) * part.height());
            bool valid = true;
            for (const auto& tile : part.tiles) {
                if (!read_sprite_tile(tile.texture, tile.source_x, tile.source_y, decoded, vram,
                                      palette)) {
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
                        part.pixels[offset + y * width + x] =
                            part.opaque ? rgba | 0xff000000u : (rgba >> 24 ? rgba : 0u);
                    }
            }
            if (!valid) {
                for (const auto& tile : part.tiles) record_fallback(*tile.poly, Fallback::TileRead);
                continue;
            }
            decoded_parts.push_back(&part);
            if (auto candidate = join_candidate(part, frame))
                candidates.push_back(*candidate);
        }

    const auto scaled = [&](int width, int height, std::span<const std::uint32_t> pixels) {
        // Source colours and dimensions describe the scaled image independently of screen
        // position and of which original tiles draw each region.
        std::uint64_t key =
            (static_cast<std::uint64_t>(width) << 32) | static_cast<std::uint64_t>(height);
        for (std::size_t i = 0; i < pixels.size(); i += 2) {
            std::uint64_t pair;
            std::memcpy(&pair, pixels.data() + i, sizeof pair);
            key = (key ^ pair) * 1099511628211ull;
        }
        return std::pair{key, callbacks.scale(key, static_cast<unsigned>(width),
                                              static_cast<unsigned>(height), pixels)};
    };
    const auto bind_tile = [&](const Tile& tile, std::uint64_t key, int x, int y, int width,
                               int height, const SpriteMask& skip = {}) {
        const float inv_width = 1.0f / static_cast<float>(width);
        const float inv_height = 1.0f / static_cast<float>(height);
        callbacks.bind(tile.poly->first, key,
                       {static_cast<float>(x) * inv_width, static_cast<float>(y) * inv_height,
                        static_cast<float>(x + kTile) * inv_width,
                        static_cast<float>(y + kTile) * inv_height, skip});
    };

    std::ranges::stable_sort(candidates, {}, [](const JoinCandidate& candidate) {
        return std::pair{candidate.bounds.left, candidate.bounds.top};
    });
    for (auto it = candidates.begin(); it != candidates.end(); ++it) {
        auto& first = *it->part;
        if (first.joined)
            continue;
        for (auto next = it + 1; next != candidates.end(); ++next) {
            if (next->bounds.left >= it->bounds.right)
                break;
            auto& second = *next->part;
            if (second.joined || !it->bounds.overlaps(next->bounds))
                continue;
            const auto delta = find_join(first, second);
            if (!delta)
                continue;
            const auto [dx, dy] = *delta;
            const int left = std::min(0, dx), top = std::min(0, dy);
            const int width = std::max(first.width(), dx + second.width()) - left;
            const int height = std::max(first.height(), dy + second.height()) - top;
            if (width > kTile * kMaxTilesPerSide || height > kTile * kMaxTilesPerSide)
                continue;

            // Each occupied texel belongs to just one of the two pieces. Scale their
            // combined colour and alpha in one pass across the join and its outline.
            std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * height);
            const auto copy_part = [&](const Part& part, int x, int y) {
                for (int row = 0; row < part.height(); ++row)
                    for (int col = 0; col < part.width(); ++col)
                        if (const auto rgba = part.pixel(col, row))
                            pixels[static_cast<std::size_t>((y + row) * width + x + col)] = rgba;
            };
            copy_part(first, -left, -top);
            copy_part(second, dx - left, dy - top);
            const auto [key, result] = scaled(width, height, pixels);
            if (!result.ready)
                continue;

            // Keep each occupied texel at its original draw depth even if a third
            // sprite is drawn between the two pieces.
            const auto tile_grid = [](const Part& part) {
                std::array<std::size_t, kMaxTilesPerSide * kMaxTilesPerSide> grid{};
                for (std::size_t i = 0; i < part.tiles.size(); ++i) {
                    const auto& tile = part.tiles[i];
                    grid[(tile.row - part.top) * kMaxTilesPerSide + tile.column - part.left] =
                        i + 1;
                }
                return grid;
            };
            const auto first_grid = tile_grid(first);
            const auto second_grid = tile_grid(second);
            std::vector<SpriteMask> first_masks(first.tiles.size()),
                second_masks(second.tiles.size());
            const int right = std::min(first.width(), dx + second.width());
            const int bottom = std::min(first.height(), dy + second.height());
            for (int y = std::max(0, dy); y < bottom; ++y) {
                for (int x = std::max(0, dx); x < right; ++x) {
                    const int bx = x - dx, by = y - dy;
                    const auto a = first_grid[(y / kTile) * kMaxTilesPerSide + x / kTile];
                    const auto b = second_grid[(by / kTile) * kMaxTilesPerSide + bx / kTile];
                    if (!a || !b)
                        continue;
                    bool first_owns = first.pixel(x, y) != 0;
                    if (!first_owns && !second.pixel(bx, by)) {
                        // Filter coverage extending into transparency follows the
                        // neighboring opaque texels on the same source grid.
                        int support = 0;
                        for (int oy = -1; oy <= 1; ++oy)
                            for (int ox = -1; ox <= 1; ++ox)
                                support += (first.pixel(x + ox, y + oy) != 0) -
                                           (second.pixel(bx + ox, by + oy) != 0);
                        first_owns = support >= 0;
                    }
                    auto& skip = first_owns ? second_masks[b - 1] : first_masks[a - 1];
                    const int texel = first_owns ? (by % kTile) * kTile + bx % kTile
                                                 : (y % kTile) * kTile + x % kTile;
                    skip[texel / 32] |= 1u << (texel % 32);
                }
            }
            const auto bind_part = [&](const Part& part, int offset_x, int offset_y,
                                       const std::vector<SpriteMask>& masks) {
                for (std::size_t index = 0; index < part.tiles.size(); ++index) {
                    const auto& tile = part.tiles[index];
                    bind_tile(tile, key, offset_x + (tile.column - part.left) * kTile,
                              offset_y + (tile.row - part.top) * kTile, width, height,
                              masks[index]);
                }
            };
            bind_part(first, -left, -top, first_masks);
            bind_part(second, dx - left, dy - top, second_masks);
            first.joined = second.joined = true;
            break;
        }
    }

    for (const auto* decoded_part : decoded_parts) {
        const auto& part = *decoded_part;
        if (part.joined)
            continue;
        const auto [key, result] = scaled(part.width(), part.height(), part.pixels);
        for (const auto& tile : part.tiles) {
            if (result.ready)
                bind_tile(tile, key, (tile.column - part.left) * kTile,
                          (tile.row - part.top) * kTile, part.width(), part.height());
            else
                record_fallback(*tile.poly, result.fallback, result.requested_bytes);
        }
    }
}

// These sprites are normally drawn at twice their source resolution.
// Each half step of internal resolution can use one more xBRZ level.
unsigned palette4_scale(SpriteFilter filter, unsigned viewport_width, unsigned render_width,
                        unsigned guest_width) noexcept {
    if (filter == SpriteFilter::Xbrz)
        return std::min(
            render_scale_steps(std::min(viewport_width, render_width), guest_width, true), 6u);
    return render_width >= 2 * guest_width ? 4u : 2u;
}

}  // namespace

const SpriteLayout kPalette4SpriteLayout{prepare_palette4_tiles, palette4_scale};

}  // namespace dream::render
