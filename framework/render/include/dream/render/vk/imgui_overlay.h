#pragma once

// Source compatibility for launchers that originally included the Vulkan overlay.
#include "dream/render/ui/overlay.h"
#include "dream/render/window.h"

namespace dream::render::vk {
using ::dream::render::uses_sprite_tags;
using ::dream::render::VideoFilter;
using ui::ImGuiOverlay;
}  // namespace dream::render::vk
