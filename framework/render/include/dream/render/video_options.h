#pragma once

namespace dream::render {

enum class VideoFilter { Original, ScaleNxPlus, SpriteXbrzAuto, LinearSoftening };

constexpr bool uses_sprite_tags(VideoFilter filter) noexcept {
    return filter != VideoFilter::Original;
}

}  // namespace dream::render
