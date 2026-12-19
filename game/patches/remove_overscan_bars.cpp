#include <array>

#include "dream/runtime/memory.h"

#include "display_dips.h"
#include "game/hooks/runtime.h"
#include "game/patches/registry.h"
#include "patches/patch.h"

#ifdef DREAM_WITH_RENDERER
#include <algorithm>
#include <cmath>

#include "dream/render/display_list.h"
#include "dream/render/tsp.h"
#endif

namespace dream::mslug6::patches {
namespace {

constexpr std::array<std::string_view, 1> kLegacyOverscanKeys{"character_select_overscan"};
std::uint32_t hud_row_offset = 0;

#ifdef DREAM_WITH_RENDERER

constexpr float kBand = 16.0f;
constexpr float kHeight = 480.0f;
constexpr float kTile = 256.0f;
constexpr float kLowerWallRows = kHeight - 2.0f * kBand - kTile;
constexpr float kMaxEdgeOverlap = 0.45f;
constexpr std::size_t kColumns = 3;
// The six selector wall tiles and the shared UI atlas, in submission order.
// Content hashes also work when the guest uploads the textures at other addresses.
constexpr std::array<std::uint64_t, 6> kWallHashes{0x8737ca9782d902b5ull, 0xc2b0c4ee7d2996a1ull,
                                                   0xe4c7df11cd3acb9aull, 0x38495f2ad4289ed4ull,
                                                   0x36923b85f9a613ffull, 0x931c3053a7cf66f6ull};
constexpr std::uint64_t kMaskHash = 0xb989343b27e3bd4aull;

bool near(float value, float expected) {
    return std::abs(value - expected) < 2.0f;
}

bool scene_quad(const render::Polygon& quad) {
    return quad.count == 4 && quad.pcw == 0x828c000a && quad.isp == 0xc8000000 &&
           quad.tile_clip == 0;
}

bool textured_quad(const render::Polygon& quad, const boot::TextureHash& texture_hash,
                   std::uint64_t hash) {
    return scene_quad(quad) && texture_hash(quad) == hash;
}

bool selector_wall(const render::Frame& frame, std::span<const render::Polygon> list,
                   const boot::TextureHash& texture_hash) {
    if (list.size() < kWallHashes.size() + 2)
        return false;
    const auto vertices = std::span(frame.vertices);
    for (std::size_t i = 0; i < kWallHashes.size(); ++i) {
        const auto& quad = list[i];
        if (!textured_quad(quad, texture_hash, kWallHashes[i]))
            return false;
        const auto tile = vertices.subspan(quad.first, quad.count);
        const float x = static_cast<float>(i % kColumns) * kTile;
        const float y = kBand + static_cast<float>(i / kColumns) * kTile;
        if (!near(tile[0].x, x) || !near(tile[0].y, y) || !near(tile[3].x, x + kTile) ||
            !near(tile[3].y, y + kTile))
            return false;
    }
    for (std::size_t band = 0; band < 2; ++band) {
        const auto& quad = list[kWallHashes.size() + band];
        if (!textured_quad(quad, texture_hash, kMaskHash))
            return false;
        const auto mask = vertices.subspan(quad.first, quad.count);
        const float y = band == 0 ? 0.0f : kHeight - kBand;
        if (!near(mask[0].x, 0.0f) || !near(mask[0].y, y) || !near(mask[3].x, 640.0f) ||
            !near(mask[3].y, y + kBand))
            return false;
    }
    return true;
}

void extend_wall(render::Frame& frame, std::vector<render::Polygon>& list) {
    frame.vertices.reserve(frame.vertices.size() + kWallHashes.size() * 4);
    std::array<render::Polygon, kWallHashes.size()> strips{};
    for (std::size_t band = 0; band < 2; ++band) {
        const auto& mask = list[kWallHashes.size() + band];
        const auto mask_vertices = std::span(frame.vertices).subspan(mask.first, mask.count);
        // Reuse the mask's depth so the wall extension sits beneath the selector UI.
        const float depth = std::ranges::max(mask_vertices, {}, &render::Vertex::z).z;
        const bool top = band == 0;
        const float native_edge = top ? kBand : kHeight - kBand;
        const auto [mask_top, mask_bottom] =
            std::ranges::minmax_element(mask_vertices, {}, &render::Vertex::y);
        for (std::size_t col = 0; col < kColumns; ++col) {
            const std::size_t i = band * kColumns + col;
            const auto& tile = list[i];
            auto& strip = strips[i];
            strip = tile;
            strip.first = static_cast<std::uint32_t>(frame.vertices.size());
            const auto wall = std::span(frame.vertices).subspan(tile.first, tile.count);
            const float bottom_v = kLowerWallRows / kTile;
            const float wall_edge = top ? std::max(wall[0].y, wall[2].y)
                                        : std::min(std::lerp(wall[0].y, wall[1].y, bottom_v),
                                                   std::lerp(wall[2].y, wall[3].y, bottom_v));
            // Cover the fractional edge of the mask or padding at higher render scales.
            // The nearest native pixel centre inside the 448-line region stays untouched.
            const float inner_limit = native_edge + (top ? kMaxEdgeOverlap : -kMaxEdgeOverlap);
            const float edge =
                top ? std::clamp(std::max(mask_bottom->y, wall_edge), native_edge, inner_limit)
                    : std::clamp(std::min(mask_top->y, wall_edge), inner_limit, native_edge);
            // The bottom tiles contain 192 rows of wall followed by white padding.
            // Pull a linear sample back by half a texel at that boundary.
            const float last_wall_v =
                (kLowerWallRows - (render::tsp_filter_mode(tile.tsp) ? 0.5f : 0.0f)) / kTile;
            const float source_v = top ? kBand / kTile : last_wall_v;
            for (unsigned corner = 0; corner < 4; ++corner) {
                auto v = frame.vertices[tile.first + corner];
                const bool lower = (corner & 1u) != 0;
                v.x = static_cast<float>(col + ((corner & 2u) != 0)) * kTile;
                v.y = top ? (lower ? edge : 0.0f) : (lower ? kHeight : edge);
                v.z = depth;
                v.v = lower ? source_v - kBand / kTile : source_v;
                frame.vertices.push_back(v);
            }
        }
    }
    const auto masks =
        list.erase(list.begin() + kWallHashes.size(), list.begin() + kWallHashes.size() + 2);
    list.insert(masks, strips.begin(), strips.end());
}

// Identify the scene by the atlas containing its two black masks. The underlying
// art can change on every frame (especially during MISSION ALL OVER).
struct EdgeRow {
    std::size_t first, count;
    float y0, y1;
};

struct SceneLayout {
    std::size_t mask;
    std::uint64_t atlas;
    std::span<const EdgeRow> rows;
    std::size_t staff_text = 0;
};

// Submission order in the translucent list. Only include rows that end at a
// border. GAME OVER scanlines and ranking smoke already span the entire screen.
constexpr EdgeRow kMission[] = {
    {0, 3, 16, 272},  {3, 3, 272, 528},   // background
    {6, 2, 16, 272},                      // flash
    {10, 3, 16, 240}, {13, 3, 240, 464},  // vignette
};
constexpr EdgeRow kStaff[] = {
    {0, 3, 16, 272},
    {3, 3, 272, 528},
    {8, 4, 16, 144},
    {12, 4, 336, 464},  // independently scrolling blueprints
};
constexpr EdgeRow kGameOver[] = {{0, 3, 16, 272}, {3, 3, 272, 464}};
constexpr EdgeRow kRanking[] = {{0, 3, 16, 128}, {6, 3, 288, 464}};
constexpr SceneLayout kScenes[] = {
    {8, 0xfde3054c373f6249ull, kMission},
    {6, 0x80921468ce3bff45ull, kStaff, 16},
    {14, 0x52d897b9516bc1bcull, kGameOver},
    {23, 0xa150439edb6694bcull, kRanking},
};

bool scene_matches(const render::Frame& frame, std::span<const render::Polygon> list,
                   const SceneLayout& scene, const boot::TextureHash& texture_hash) {
    if (list.size() < scene.mask + 2)
        return false;
    const auto vertices = std::span(frame.vertices);
    for (std::size_t i = 0; i < 2; ++i) {
        const auto& mask = list[scene.mask + i];
        if (!scene_quad(mask))
            return false;
        const auto v = vertices.subspan(mask.first, 4);
        const float y = i == 0 ? 0.0f : kHeight - kBand;
        // Some lower masks overshoot the framebuffer by just over two pixels.
        if (!near(v[0].x, 0) || !near(v[0].y, y) || !near(v[3].x, 640) ||
            std::abs(v[3].y - (y + kBand)) > 3.0f || v[0].u != 0 || v[0].v != 0.9375f ||
            v[3].u != 0.0625f || v[3].v != 1 || texture_hash(mask) != scene.atlas)
            return false;
    }
    for (const auto& row : scene.rows) {
        if (list.size() < row.first + row.count)
            return false;
        for (const auto& p : list.subspan(row.first, row.count)) {
            if (!scene_quad(p))
                return false;
            const auto v = vertices.subspan(p.first, 4);
            if (!near(v[0].y, row.y0) || !near(v[1].y, row.y1) || !near(v[2].y, row.y0) ||
                !near(v[3].y, row.y1))
                return false;
        }
    }
    return true;
}

// Reflect only the outer rows. Keep X, U, colour, blending and depth from the
// original quad so the new strips follow its motion and sort below later effects.
render::Polygon mirror_edge(render::Frame& frame, render::Polygon p, const EdgeRow& row) {
    const auto first = p.first;
    p.first = static_cast<std::uint32_t>(frame.vertices.size());
    const bool top = row.y0 == kBand;
    const float outer = top ? 0.0f : kHeight;
    for (unsigned side : {0u, 2u}) {
        auto a = frame.vertices[first + side];
        auto b = frame.vertices[first + side + 1];
        const float dv = (b.v - a.v) / (b.y - a.y);
        // The ending submits full 256-row lower tiles with 64 rows of white padding.
        if (row.y1 > kHeight) {
            b.y = a.y + kLowerWallRows;
            b.v = a.v + kLowerWallRows * dv;
        }
        if (top) {
            b = a;
            a.v += (a.y - outer) * dv;
            a.y = outer;
        } else {
            a = b;
            b.v += (b.y - outer) * dv;
            b.y = outer;
        }
        frame.vertices.push_back(a);
        frame.vertices.push_back(b);
    }
    return p;
}

// The masks also hid the staff roll as it entered and left the screen. Keep
// its original viewport without clipping the blueprints or the credit counter.
void clip_staff_text(const render::Frame& frame, std::span<render::Polygon> text) {
    for (auto& p : text) {
        if (!scene_quad(p))
            continue;
        const auto v = std::span(frame.vertices).subspan(p.first, 4);
        if (!near(v[0].x, 192) || !near(v[3].x, 448) || !near(v[3].y - v[0].y, 32))
            continue;
        p.tile_clip = 2;
        p.clip_x0 = 0;
        p.clip_x1 = 640;
        p.clip_y0 = static_cast<std::uint16_t>(kBand);
        p.clip_y1 = static_cast<std::uint16_t>(kHeight - kBand);
    }
}

void extend_scene(render::Frame& frame, std::vector<render::Polygon>& list,
                  const SceneLayout& scene) {
    if (scene.staff_text)
        clip_staff_text(frame, std::span(list).subspan(scene.staff_text));

    std::size_t count = 0;
    for (const auto& row : scene.rows) count += row.count;
    frame.vertices.reserve(frame.vertices.size() + count * 4);
    // All source quads refer to the original list. Append before erasing the
    // masks so that no source indices shift while copying.
    list.reserve(list.size() + count);
    for (const auto& row : scene.rows) {
        for (std::size_t i = row.first; i < row.first + row.count; ++i)
            list.push_back(mirror_edge(frame, list[i], row));
    }
    list.erase(list.begin() + scene.mask, list.begin() + scene.mask + 2);
}

#endif

class RemoveOverscanBars final : public boot::Patch {
public:
    RemoveOverscanBars()
        : Patch({"remove_overscan_bars", "patch.remove_overscan_bars",
                 "Remove the 480p masks and extend select, ending and ranking backgrounds.",
                 MenuOption::toggle(true), false, kLegacyOverscanKeys}) {}

    bool configure(int value, const boot::PatchOptions& options) override {
        const bool enabled = value != 0;
        enabled_ = enabled && options.game_id == "mslug6" && options.atomiswave &&
                   options.window_presentation;
        hud_row_offset = enabled_ ? 1u : 0u;
        return enabled_;
    }

    bool requires_full_height() const override { return enabled_; }

#ifdef DREAM_WITH_RENDERER
    std::optional<std::uint32_t> capture_render_background(System&) const override {
        return enabled_ ? std::optional{0u} : std::nullopt;
    }

    void on_render_background(std::uint32_t, render::Frame& frame, const render::Polygon&,
                              const boot::TextureHash& texture_hash,
                              bool show_overscan) const override {
        if (!show_overscan)
            return;
        auto& list = frame.lists[static_cast<unsigned>(render::ListType::Translucent)];
        if (selector_wall(frame, list, texture_hash)) {
            extend_wall(frame, list);
            return;
        }
        for (const auto& scene : kScenes) {
            if (scene_matches(frame, list, scene, texture_hash)) {
                extend_scene(frame, list, scene);
                return;
            }
        }
    }
#endif

private:
    bool enabled_ = false;
};

}  // namespace

bool skip_gameplay_overscan(Memory& memory) {
    // The other branch in the mask routine draws the separate debug display layout.
    constexpr std::uint32_t kAlternateMask = 1u << 22;
    return hud_row_offset != 0 && (memory.read32(kDisplayDips) & kAlternateMask) == 0;
}

std::uint32_t overscan_hud_row_offset() noexcept {
    return hud_row_offset;
}

std::unique_ptr<boot::Patch> make_remove_overscan_bars_patch() {
    return std::make_unique<RemoveOverscanBars>();
}

}  // namespace dream::mslug6::patches
