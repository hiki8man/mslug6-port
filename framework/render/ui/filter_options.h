#pragma once

#include <algorithm>
#include <optional>
#include <vector>

#include "dream/render/backend.h"
#include "dream/render/video_options.h"

namespace dream::render::ui {

inline constexpr VideoFilterOption kPlainVideo{VideoFilter::Original, "original",
                                               "video.filter_original"};

inline std::vector<VideoFilterOption> menu_filters(const VideoFilterProfile& profile,
                                                   Backend backend, bool enabled) {
    std::vector<VideoFilterOption> result;
    if (enabled) {
        for (const auto& option : profile.options) {
            if (supports_advanced_filters(backend) || !needs_advanced_filters(option.mode))
                result.push_back(option);
        }
    }
    if (result.empty())
        result.push_back(kPlainVideo);
    return result;
}

inline std::optional<VideoFilter> parse_filter(const VideoFilterProfile& profile,
                                               std::string_view key) {
    for (const auto& option : profile.options)
        if (option.key == key)
            return option.mode;
    for (const auto& alias : profile.aliases)
        if (alias.key == key)
            return alias.mode;
    return std::nullopt;
}

inline std::string_view saved_filter_key(const VideoFilterProfile& profile, VideoFilter mode) {
    for (const auto& option : profile.options)
        if (option.mode == mode)
            return option.key;
    return profile.options.empty() ? kPlainVideo.key : profile.options.front().key;
}

}  // namespace dream::render::ui
