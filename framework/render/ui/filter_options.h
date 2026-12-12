#pragma once

#include <array>
#include <string_view>

#include "dream/render/video_options.h"

namespace dream::render::ui {

struct VideoFilterOption {
    VideoFilter mode;
    std::string_view key;
    const char* label;
};

inline constexpr std::array kVideoFilters{
    VideoFilterOption{VideoFilter::Original, "original", "video.filter_original"},
    VideoFilterOption{VideoFilter::LinearSoftening, "linear_softening",
                      "video.filter_linear_softening"},
    VideoFilterOption{VideoFilter::ScaleNxPlus, "scale_nx_plus", "video.filter_scale_nx_plus"},
    VideoFilterOption{VideoFilter::SpriteXbrzAuto, "sprite_xbrz_auto", "video.filter_sprite_xbrz"},
};

}  // namespace dream::render::ui
