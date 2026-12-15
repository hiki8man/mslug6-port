#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>

#include "dream/render/frontend/device.h"
#include "dream/render/ui/overlay_device.h"
#include "dream/render/window.h"
#ifdef DREAM_WITH_VULKAN
#include "dream/render/vk/present.h"
#endif

namespace dream::render::frontend {

// Non-owning description of one presentation on the window thread. The caller retains
// the scanout and GPU resources. The overlay draws directly into the same backbuffer.
struct Presenter : Scanout {
    using Result = PresentResult;
    ui::OverlayDevice& overlay;

#ifdef DREAM_WITH_VULKAN
    Result present_vulkan(vk::Presenter& presenter, VkImageView view, VkExtent2D guest) const;
#endif

    template <class Device, class Invalidate>
    Result present_surface(Device& device, std::optional<std::size_t> target_index,
                           [[maybe_unused]] Invalidate invalidate) const {
        const auto extent = window.drawable_extent();
        if (!extent.width || !extent.height)
            return std::nullopt;
        auto& api = device.api;
        const auto* source = pixels;
#ifdef DREAM_WITH_DX9_CLASSIC
        if constexpr (requires { api.device_lost(); }) {
            if (device.lost()) {
                const auto release = [&] {
                    overlay.before_dx9_reset();
                    device.images = {};
                    device.scratch = {};
                    // A reset invalidates GPU scanout. CPU-only frames remain valid.
                    if (target_index) {
                        target_index.reset();
                        source = nullptr;
                    }
                    invalidate();
                };
                if (!api.prepare_frame(extent.width, extent.height, release,
                                       [&] { return overlay.after_dx9_reset(); })) {
                    if (device.lost())
                        return std::nullopt;
                    throw std::runtime_error(api.error());
                }
            }
        }
#endif
        if (!api.begin_present(extent.width, extent.height)) {
            if (device.lost())
                return std::nullopt;
            throw std::runtime_error(api.error());
        }
        const auto* target = target_index ? &device.images[*target_index] : nullptr;
        if constexpr (Device::has_sprite_compute)
            api.present_image(target, source, width, height, presentation, smooth);
        else
            api.present_image(target, source, width, height, presentation);
        const auto actions = overlay.draw_overlay(state);
        if (!api.end_present(capture_presented)) {
            if (device.lost())
                return std::nullopt;
            throw std::runtime_error(api.error());
        }
        return actions;
    }
};

}  // namespace dream::render::frontend
