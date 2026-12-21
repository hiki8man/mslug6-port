#pragma once

#include <cstdint>

#include "dream/render/presentation.h"
#include "dream/render/sprite_filter.h"
#include "dream/render/video_options.h"

namespace dream::render::frontend {

inline constexpr std::uint32_t kGuestWidth = 640;
inline constexpr std::uint32_t kGuestHeight = 480;

struct SpriteSelection {
    SpriteFilter algorithm = SpriteFilter::ScaleNxPlus;
    unsigned level = 0;
};

// All APIs size scanout targets the same way. An RTT or an unrecognized
// destination uses the native scratch target, irrespective of the window.
struct DrawPlan {
    std::uint32_t width = kGuestWidth;
    std::uint32_t height = kGuestHeight;
    PresentationRect viewport{};
    VideoFilter filter = VideoFilter::Original;
    bool tagged = false;
    bool writeback = false;

    // Resizing can fail. Select a pipeline against the actual target width.
    constexpr SpriteSelection sprites(std::uint32_t actual_width) const noexcept {
        if (!tagged || !uses_sprite_tags(filter))
            return {};
        if (filter == VideoFilter::SpriteXbrzAuto)
            return {SpriteFilter::Xbrz, sprite_xbrz_scale(viewport, actual_width, kGuestWidth)};
        return {filter == VideoFilter::LinearSoftening ? SpriteFilter::LinearSoftening
                                                       : SpriteFilter::ScaleNxPlus,
                actual_width >= 2 * kGuestWidth ? 4u : 2u};
    }

    constexpr float integer_step(std::uint32_t actual_width) const noexcept {
        if (filter != VideoFilter::SpriteXbrzAuto || writeback)
            return 0;
        const auto integer_width = actual_width - actual_width % kGuestWidth;
        return !integer_width || actual_width == integer_width
                   ? 0.0f
                   : static_cast<float>(actual_width) / static_cast<float>(integer_width);
    }
};

constexpr DrawPlan plan_draw(std::uint32_t width, std::uint32_t height, VerticalCrop crop,
                             unsigned fixed_steps, VideoFilter filter, bool tagged, bool writeback,
                             bool scanout) noexcept {
    DrawPlan plan{};
    plan.writeback = writeback;
    if (!scanout)
        return plan;
    plan.filter = filter;
    plan.tagged = tagged;
    plan.viewport = fit_presentation(width, height, kGuestWidth, crop.visible_height(kGuestHeight));
    const auto steps = render_scale_steps(plan.viewport.width, kGuestWidth,
                                          filter == VideoFilter::SpriteXbrzAuto, fixed_steps);
    plan.width = kGuestWidth * steps / 2;
    plan.height = kGuestHeight * steps / 2;
    return plan;
}
}  // namespace dream::render::frontend
