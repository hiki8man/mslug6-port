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
    const SpriteLayout* sprite_layout = nullptr;
    bool writeback = false;

    // Resizing can fail. Select a pipeline against the actual target width.
    constexpr SpriteSelection sprites(std::uint32_t actual_width) const noexcept {
        if (!sprite_layout || !uses_sprite_tags(filter))
            return {};
        const auto algorithm = filter == VideoFilter::SpriteXbrzAuto ? SpriteFilter::Xbrz
                               : filter == VideoFilter::LinearSoftening
                                   ? SpriteFilter::LinearSoftening
                                   : SpriteFilter::ScaleNxPlus;
        const auto level =
            sprite_layout->scale(algorithm, viewport.width, actual_width, kGuestWidth);
        if (level == 2 || level == 4 ||
            (algorithm == SpriteFilter::Xbrz && level >= 2 && level <= 6))
            return {algorithm, level};
        return {};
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
                             bool scanout, const SpriteLayout* layout) noexcept {
    DrawPlan plan{};
    plan.writeback = writeback;
    if (!scanout)
        return plan;
    // Preserve the same resolution on frames where this layout has no tagged draws.
    if (layout && layout->valid()) {
        plan.filter = filter;
        if (tagged)
            plan.sprite_layout = layout;
    }
    plan.viewport = fit_presentation(width, height, kGuestWidth, crop.visible_height(kGuestHeight));
#ifdef DREAM_NATIVE_SCALE
    const auto steps = fixed_steps ? fixed_steps
                       : plan.filter == VideoFilter::Original
                           ? 2u
                           : render_scale_steps(plan.viewport.width, kGuestWidth,
                                                plan.filter == VideoFilter::SpriteXbrzAuto, 0);
#else
    const auto steps = render_scale_steps(plan.viewport.width, kGuestWidth,
                                          plan.filter == VideoFilter::SpriteXbrzAuto, fixed_steps);
#endif
    plan.width = kGuestWidth * steps / 2;
    plan.height = kGuestHeight * steps / 2;
    return plan;
}
}  // namespace dream::render::frontend
