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

bool textured_quad(const render::Polygon& quad, const boot::TextureHash& texture_hash,
                   std::uint64_t hash) {
    return quad.count == 4 && quad.pcw == 0x828c000a && quad.isp == 0xc8000000 &&
           quad.tile_clip == 0 && texture_hash(quad) == hash;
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

#endif

class RemoveOverscanBars final : public boot::Patch {
public:
    RemoveOverscanBars()
        : Patch({"remove_overscan_bars", "patch.remove_overscan_bars",
                 "Remove the 480p masks and extend the character select wall.",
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
        if (selector_wall(frame, list, texture_hash))
            extend_wall(frame, list);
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
