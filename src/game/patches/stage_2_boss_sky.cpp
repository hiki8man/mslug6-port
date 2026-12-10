#include "runtime/boot/patches/patch.h"

#ifdef DREAM_WITH_RENDERER
#include <algorithm>
#include <array>
#include <miniz.h>

#include "display_dips.h"
#include "dream/render/display_list.h"
#include "dream/render/texture.h"
#include "dream/runtime/system.h"
#endif

namespace dream::boot {
namespace {

#ifdef DREAM_WITH_RENDERER

// The sky tiles in MS6_0204.afs are 256x256 RGB565 VQ images. Each CRC covers
// the 2 KiB codebook and all 16 KiB of indices, regardless of the VRAM address.
constexpr std::array<std::uint32_t, 15> kSlopeSkyCrcs{
    0xe25aa62a, 0xde03d9bb, 0x529f6428, 0x5a140f26, 0xa5babfde,
    0xef864896, 0x27a67a86, 0x29cfb915, 0xdf048c59, 0x6c918857,
    0x559c2179, 0x3b095429, 0xdb3e1366, 0x649aa98a, 0x8e35cea8,
};
constexpr std::uint32_t kOriginalBackdrop = 0x00203850;
constexpr std::uint32_t kRgbMask = 0x00ffffff;
// RGB565 0x326d decodes to (49, 77, 107). At the game's standard 0xc0
// modulation, the renderer rounds those channels to (37, 58, 81).
constexpr std::uint32_t kFullBrightness = 0xffffffff;
constexpr std::uint32_t kNormalBrightness = 0xffc0c0c0;
constexpr std::uint32_t kFullBrightnessSky = 0x00314d6b;
constexpr std::uint32_t kNormalBrightnessSky = 0x00253a51;

bool is_slope_sky(const render::Polygon& polygon, std::span<const std::uint8_t> vram) {
    // This layer is modulated by the vertex colour, blended with source alpha and has no fog.
    // Sampling options can change in the debug menu without changing the solid sky colour.
    constexpr std::uint32_t kSamplerBits = 0x0007f000;
    if (polygon.pcw != 0x828c000a || polygon.count != 4 ||
        (polygon.tsp & ~kSamplerBits) != (0x949184edu & ~kSamplerBits))
        return false;

    render::TextureInfo texture;
    if (!render::describe_texture(polygon.tcw, polygon.tsp, 0, texture) ||
        texture.format != render::PixelFormat::Rgb565 || !texture.vq || texture.mipmapped)
        return false;
    const auto bytes = texture.size_bytes();
    if (texture.address > vram.size() || bytes > vram.size() - texture.address)
        return false;

    const auto crc = static_cast<std::uint32_t>(mz_crc32(0, vram.data() + texture.address, bytes));
    return std::ranges::find(kSlopeSkyCrcs, crc) != kSlopeSkyCrcs.end();
}

#endif

class Stage2BossSky final : public Patch {
public:
    Stage2BossSky()
        : Patch({"stage_2_boss_sky", "patch.stage_2_boss_sky",
                 "Match the Stage 2 boss slope backdrop to the sky at normal or full brightness.",
                 true}) {}

    bool configure(bool enabled, const PatchOptions& options) override {
        enabled_ = enabled && options.game_id == "mslug6" && options.atomiswave;
        return enabled_;
    }

#ifdef DREAM_WITH_RENDERER
    std::optional<std::uint32_t> capture_render_background(System& sys) const override {
        if (!enabled_)
            return std::nullopt;
        const auto dips = sys.memory.read32(mslug6::kDisplayDips);
        return (dips & mslug6::kMaximumBrightnessDip) ? kFullBrightness : kNormalBrightness;
    }

    void on_render_background(std::uint32_t brightness, render::Frame& frame,
                              const render::Polygon& background,
                              std::span<const std::uint8_t> vram) const override {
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
            if (!is_slope_sky(polygon, vram))
                continue;

            // The DIP chooses the colour. During a fade, the submitted sky can use
            // a different modulation, so keep the game's backdrop until it settles.
            const auto sky = vertices.subspan(polygon.first, polygon.count);
            if (!std::ranges::all_of(sky, [brightness](const render::Vertex& vertex) {
                    return vertex.base == brightness;
                }))
                continue;

            const auto colour = brightness == kFullBrightness ? kFullBrightnessSky
                                                              : kNormalBrightnessSky;
            for (auto& vertex : backdrop)
                vertex.base = (vertex.base & ~kRgbMask) | colour;
            return;
        }
    }
#endif

private:
    bool enabled_ = false;
};

}  // namespace

std::unique_ptr<Patch> make_stage_2_boss_sky_patch() {
    return std::make_unique<Stage2BossSky>();
}

}  // namespace dream::boot
