#pragma once

#include <array>

#include "dream/render/video_options.h"

namespace game::video {

using dream::render::FilterAlias;
using dream::render::LegacyFilterFlag;
using dream::render::VideoFilter;
using dream::render::VideoFilterOption;

inline constexpr std::array options{
    VideoFilterOption{VideoFilter::Original, "original", "video.filter_original"},
    VideoFilterOption{VideoFilter::LinearSoftening, "linear_softening",
                      "video.filter_linear_softening"},
    VideoFilterOption{VideoFilter::SpriteXbrzAuto, "sprite_xbrz_auto", "video.filter_sprite_xbrz"},
};

// Retired choices map to this game's original rendering policy.
inline constexpr std::array aliases{
    FilterAlias{"scale_nx_plus", VideoFilter::Original},
    FilterAlias{"scale_nx_plus_3x", VideoFilter::Original},
    FilterAlias{"scale2x", VideoFilter::Original},
    FilterAlias{"scale_hq_2x", VideoFilter::Original},
    FilterAlias{"sprite_linear", VideoFilter::Original},
};

inline constexpr std::array legacy_flags{
    LegacyFilterFlag{"sprite_xbrz_auto", VideoFilter::SpriteXbrzAuto, true},
    LegacyFilterFlag{"sprite_xbrz_2x", VideoFilter::SpriteXbrzAuto},
};

inline constexpr dream::render::VideoFilterProfile filters{options, aliases, legacy_flags};

}  // namespace game::video
