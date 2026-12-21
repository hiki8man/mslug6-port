#pragma once

#include <algorithm>
#include <cstdint>
#include <numeric>

namespace dream::render {

struct PresentationRect {
    std::uint32_t x = 0, y = 0, width = 0, height = 0;
};

// Fill the largest centred rectangle at the guest's aspect ratio. The presenter chooses nearest
// sampling when that rectangle is an exact enlargement of the source texture.
constexpr PresentationRect fit_presentation(std::uint32_t target_width, std::uint32_t target_height,
                                            std::uint32_t guest_width,
                                            std::uint32_t guest_height) noexcept {
    if (!target_width || !target_height || !guest_width || !guest_height)
        return {};

    const auto divisor = std::gcd(guest_width, guest_height);
    const auto aspect_width = guest_width / divisor;
    const auto aspect_height = guest_height / divisor;
    const auto units = std::min(target_width / aspect_width, target_height / aspect_height);
    if (units) {
        const auto width = units * aspect_width;
        const auto height = units * aspect_height;
        return {(target_width - width) / 2, (target_height - height) / 2, width, height};
    }

    // An unusually small surface may not have room for one exact aspect-ratio unit.
    auto width = target_width;
    auto height = target_height;
    const auto width_ratio = static_cast<std::uint64_t>(target_width) * guest_height;
    const auto height_ratio = static_cast<std::uint64_t>(target_height) * guest_width;
    if (width_ratio > height_ratio)
        width = std::max(1u, static_cast<std::uint32_t>(height_ratio / guest_height));
    else
        height = std::max(1u, static_cast<std::uint32_t>(width_ratio / guest_width));
    return {(target_width - width) / 2, (target_height - height) / 2, width, height};
}

// A game can opt into trimming rows from the native 480-line picture. An
// empty or invalid interval leaves the full picture and no crop control.
struct VerticalCrop {
    static constexpr std::uint32_t lines = 480;
    std::uint32_t top = 0, bottom = 0;

    constexpr bool available() const noexcept {
        return (top || bottom) && top < lines && bottom < lines - top;
    }

    constexpr std::uint32_t visible_height(std::uint32_t height = lines) const noexcept {
        if (!available())
            return height;
        return static_cast<std::uint32_t>(std::uint64_t{height} * (lines - top - bottom) / lines);
    }

    constexpr float top_uv() const noexcept {
        return available() ? static_cast<float>(top) / lines : 0.0f;
    }
    constexpr float bottom_uv() const noexcept {
        return available() ? static_cast<float>(bottom) / lines : 0.0f;
    }
    constexpr float uv_span() const noexcept { return 1.0f - (top_uv() + bottom_uv()); }
};

// Only the final scanout may stretch. The offscreen render size and sprite
// filters continue to use the aspect-fitted viewport from plan_draw.
struct PresentationOptions {
    VerticalCrop crop{};
    bool stretch = false;

    constexpr std::uint32_t visible_height(std::uint32_t guest_height = 480) const noexcept {
        return crop.visible_height(guest_height);
    }

    constexpr PresentationRect viewport(std::uint32_t width, std::uint32_t height,
                                        std::uint32_t guest_width = 640,
                                        std::uint32_t guest_height = 480) const noexcept {
        if (!width || !height || !guest_width || !guest_height)
            return {};
        if (stretch)
            return {0, 0, width, height};
        return fit_presentation(width, height, guest_width, visible_height(guest_height));
    }
};

// Two steps equal the guest's native size. Round down to the requested half or whole step
// and preserve the guest's native resolution when the window is smaller.
constexpr unsigned render_scale_steps(std::uint32_t viewport_width, std::uint32_t guest_width,
                                      bool half_steps, unsigned fixed_steps = 0) noexcept {
    unsigned steps = fixed_steps;
    if (!steps) {
        const auto viewport_steps =
            guest_width ? std::uint64_t{viewport_width} * 2 / guest_width : 2;
        steps =
            static_cast<unsigned>(std::clamp(viewport_steps, std::uint64_t{2}, std::uint64_t{8}));
    }
    return half_steps ? steps : steps - steps % 2;
}

// Game sprites are normally drawn at twice their source resolution, so each
// half step of internal resolution can use one more xBRZ level.
constexpr unsigned sprite_xbrz_scale(PresentationRect viewport, std::uint32_t render_width,
                                     std::uint32_t guest_width) noexcept {
    return std::min(render_scale_steps(std::min(viewport.width, render_width), guest_width, true),
                    6u);
}

}  // namespace dream::render
