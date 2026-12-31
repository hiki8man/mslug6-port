#include "game/patches/registry.h"
#include "patches/patch.h"

#ifdef DREAM_WITH_RENDERER
#include <algorithm>
#include <array>

#include "dream/render/display_list.h"
#include "dream/render/texture.h"
#include "dream/runtime/system.h"

#include "display_dips.h"
#endif

namespace dream::mslug6::patches {
namespace {

#ifdef DREAM_WITH_RENDERER

// MS6_0204.afs, entries 112-113, 119-121, 127-128, 134-135, 142-143,
// 149-151, 157-158 and 164-165 (zero-based). Three tiles repeat.
// Both fixes use texture_content_hash on the 2048-byte VQ codebook followed
// by 16384 index bytes. Regenerate these signatures if that hash changes.
constexpr std::array<std::uint64_t, 15> kSlopeSkyHashes{
    0x8e700d60ac5d81acull, 0xb6c7ca3a4625712aull, 0xc62046cd4f1ec82cull, 0xdce80eddf740f00cull,
    0x748433c7f35431e5ull, 0xead73b6952c9d2e6ull, 0x4131962c6bc16814ull, 0x53c90403e2c4dfaaull,
    0x3de0f0b773e18ac9ull, 0x4d794185d5f994d2ull, 0x601e8010e19c9c94ull, 0x0f37728f23dac8d6ull,
    0xffab85a0341fad50ull, 0x1121f9f45f0f642aull, 0xa94395b3f6c920b9ull,
};
constexpr std::uint32_t kOriginalBackdrop = 0x00203850;
constexpr std::uint32_t kRgbMask = 0x00ffffff;
// RGB565 0x326d decodes to (49, 77, 107). At the game's standard 0xc0
// modulation, the renderer rounds those channels to (37, 58, 81).
constexpr std::uint32_t kFullBrightness = 0xffffffff;
constexpr std::uint32_t kNormalBrightness = 0xffc0c0c0;
constexpr std::uint32_t kFullBrightnessSky = 0x00314d6b;
constexpr std::uint32_t kNormalBrightnessSky = 0x00253a51;
constexpr std::size_t kTileSide = 256;

bool is_slope_sky(std::uint64_t content_hash) {
    return std::ranges::find(kSlopeSkyHashes, content_hash) != kSlopeSkyHashes.end();
}

bool draws_slope_sky(const render::Polygon& polygon, const boot::TextureHash& texture_hash) {
    // This layer is modulated by the vertex colour, blended with source alpha and has no fog.
    // Sampling options can change in the debug menu without changing the solid sky colour.
    constexpr std::uint32_t kSamplerBits = 0x0007f000;
    return polygon.pcw == 0x828c000a && polygon.count == 4 &&
           (polygon.tsp & ~kSamplerBits) == (0x949184edu & ~kSamplerBits) &&
           is_slope_sky(texture_hash(polygon));
}

void repair_sky_edges(std::span<std::uint32_t> pixels) {
    // The three dark edge colours measured in the captures come from RGB565
    // 0x2a4c, 0x2a6d and 0x324c. Only fill them where two inner texels are flat sky.
    constexpr std::uint32_t kSky = 0xff6b4d31;
    const auto repair = [pixels](std::size_t outer, std::size_t next, std::size_t inner,
                                 std::size_t farther) {
        if (pixels[inner] != kSky || pixels[farther] != kSky)
            return;
        for (const auto index : {outer, next}) {
            auto& pixel = pixels[index];
            if (pixel == 0xff634929 || pixel == 0xff6b4d29 || pixel == 0xff634931)
                pixel = kSky;
        }
    };

    constexpr auto last = kTileSide - 1;
    for (std::size_t x = 0; x < kTileSide; ++x) {
        repair(x, x + kTileSide, x + 2 * kTileSide, x + 3 * kTileSide);
        const auto bottom = last * kTileSide + x;
        repair(bottom, bottom - kTileSide, bottom - 2 * kTileSide, bottom - 3 * kTileSide);
    }
    for (std::size_t y = 2; y < kTileSide - 2; ++y) {
        const auto left = y * kTileSide;
        repair(left, left + 1, left + 2, left + 3);
        const auto right = left + last;
        repair(right, right - 1, right - 2, right - 3);
    }
}

#endif

class Stage2BossSky final : public boot::Patch {
public:
    Stage2BossSky()
        : Patch({"stage_2_boss_sky", "patch.stage_2_boss_sky",
                 "Match the Stage 2 boss backdrop to the sky and repair the sky tile borders.",
                 MenuOption::toggle(true)}) {}

    bool configure(int value, const boot::PatchOptions& options) override {
        const bool enabled = value != 0;
        enabled_ = enabled && options.game_id == "mslug6" && options.atomiswave;
        return enabled_;
    }

#ifdef DREAM_WITH_RENDERER
    void on_texture_decoded(const render::TextureInfo& texture, std::uint64_t content_hash,
                            std::span<std::uint32_t> pixels) const override {
        if (enabled_ && texture.width == kTileSide && texture.height == kTileSide &&
            texture.format == render::PixelFormat::Rgb565 && texture.vq && !texture.mipmapped &&
            is_slope_sky(content_hash))
            repair_sky_edges(pixels);
    }

    std::optional<std::uint32_t> capture_render_background(System& sys) const override {
        if (!enabled_)
            return std::nullopt;
        const auto dips = sys.memory.read32(kDisplayDips);
        return (dips & kMaximumBrightnessDip) ? kFullBrightness : kNormalBrightness;
    }

    void on_render_background(std::uint32_t brightness, render::Frame& frame,
                              const render::Polygon& background,
                              const boot::TextureHash& texture_hash, bool) const override {
        if (background.pcw != 2 || background.tsp != 0x208004c0)
            return;

        auto vertices = std::span(frame.vertices);
        auto backdrop = vertices.subspan(background.first, background.count);
        if (!std::ranges::all_of(backdrop, [](const render::Vertex& vertex) {
                return (vertex.base & kRgbMask) == kOriginalBackdrop;
            }))
            return;

        const auto& translucent = frame.lists[static_cast<unsigned>(render::ListType::Translucent)];
        for (const auto& polygon : translucent) {
            if (!draws_slope_sky(polygon, texture_hash))
                continue;

            // The DIP chooses the colour. During a fade, the submitted sky can use
            // a different modulation, so keep the game's backdrop until it settles.
            const auto sky = vertices.subspan(polygon.first, polygon.count);
            if (!std::ranges::all_of(sky, [brightness](const render::Vertex& vertex) {
                    return vertex.base == brightness;
                }))
                continue;

            const auto colour =
                brightness == kFullBrightness ? kFullBrightnessSky : kNormalBrightnessSky;
            for (auto& vertex : backdrop) vertex.base = (vertex.base & ~kRgbMask) | colour;
            return;
        }
    }
#endif

private:
    bool enabled_ = false;
};

}  // namespace

std::unique_ptr<boot::Patch> make_stage_2_boss_sky_patch() {
    return std::make_unique<Stage2BossSky>();
}

}  // namespace dream::mslug6::patches
