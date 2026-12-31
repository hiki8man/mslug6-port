#pragma once

#include <span>
#include <string_view>

namespace dream::render {

// Render policies, independent of the name a game shows or saves for a mode.
enum class VideoFilter {
    Original,
    LinearSoftening,
    SpriteXbrzAuto,
    Joined,
    OriginalPlus,
    NoSoftening,
    SpriteXbrz2x,
};

constexpr bool joins_linear_sprites(VideoFilter mode) noexcept {
    return mode == VideoFilter::Joined || mode == VideoFilter::OriginalPlus;
}

constexpr bool composites_hires_sprites(VideoFilter mode) noexcept {
    return mode == VideoFilter::OriginalPlus;
}

constexpr bool forces_point_sampling(VideoFilter mode) noexcept {
    return mode == VideoFilter::NoSoftening;
}

constexpr bool uses_native_render(VideoFilter mode) noexcept {
    return mode == VideoFilter::Joined || forces_point_sampling(mode) ||
           mode == VideoFilter::SpriteXbrz2x;
}

constexpr bool uses_sprite_tags(VideoFilter mode) noexcept {
    return mode != VideoFilter::Original && !forces_point_sampling(mode);
}

constexpr bool needs_advanced_filters(VideoFilter mode) noexcept {
    return composites_hires_sprites(mode) || mode == VideoFilter::SpriteXbrzAuto ||
           mode == VideoFilter::SpriteXbrz2x;
}

struct VideoFilterOption {
    VideoFilter mode;
    std::string_view key;
    const char* label;
};

struct FilterAlias {
    std::string_view key;
    VideoFilter mode;
};

struct LegacyFilterFlag {
    std::string_view key;
    VideoFilter mode;
    bool explicit_off_resets = false;
};

// Tables live for the lifetime of the application. The first option is the
// default and must work on every backend. Empty profiles hide the selector.
struct VideoFilterProfile {
    std::span<const VideoFilterOption> options{};
    std::span<const FilterAlias> aliases{};
    // Older boolean keys in priority order, after an explicit mode.
    std::span<const LegacyFilterFlag> legacy_flags{};

    bool enabled = true;

    constexpr VideoFilter default_mode() const noexcept {
        return options.empty() ? VideoFilter::Original : options.front().mode;
    }
};

}  // namespace dream::render
