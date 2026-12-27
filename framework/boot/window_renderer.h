#pragma once

#include <cstdio>
#include <memory>
#include <optional>
#include <string>

#include "dream/log.h"

#include "boot/boot_video.h"

namespace dream::boot {

struct RendererOptions {
    std::optional<render::Backend> preferred;
    unsigned scale_steps = 0;
    bool validation = false;
    bool hidden = false;
};

// A reset or a transition between offline play and a match keeps the working
// window. In particular its GL/Vulkan creation flags must match the new device.
template <class Factory>
std::unique_ptr<Live> open_renderer(Factory make_live, const std::string& title,
                                    const Patches& patches, const RendererOptions& options,
                                    std::string& failures) {
    auto live = make_live();
    auto& window = live->window;
    const auto preferred = options.preferred.value_or(live->imgui.preferred_backend());
    const auto first = window.is_open() ? window.backend() : preferred;
    for (const auto backend : render::backend_order(first, render::kBackends)) {
        if (!live)
            live = make_live();
        if (options.hidden && !window.is_open() &&
            !window.create(title.c_str(), 960, 720, options.validation, 0.f, backend, true)) {
            live->error = window.error();
        } else if (live->start(options.scale_steps, options.validation, title, patches, backend)) {
            const auto requested =
                preferred == render::Backend::Automatic ? render::kDefaultBackend : preferred;
            live->imgui.set_active_backend(backend, backend != requested);
            DREAM_LOG_INFO(Video, "Renderer=%s fallback=%d", render::backend_name(backend),
                           backend != requested);
            std::printf("renderer: %s%s\n", render::backend_name(backend),
                        backend != requested ? " (fallback)" : "");
            return live;
        }
        DREAM_LOG_WARN(Video, "Renderer unavailable: %s", render::backend_name(backend));
        std::fprintf(stderr, "%s unavailable: %s\n", render::backend_name(backend),
                     live->error.c_str());
        failures += std::string(render::backend_name(backend)) + ": " + live->error + "\n";
        // Release device resources before destroying the native window.
        live.reset();
        window.destroy();
    }
    return {};
}

}  // namespace dream::boot
