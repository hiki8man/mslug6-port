#pragma once

#include <algorithm>
#include <array>
#include <string_view>

namespace dream::render {

enum class Backend { Automatic, Vulkan, Direct3D11, Direct3D9Ex, Direct3D9, OpenGL };

// The order here is also the default probe order. Only compiled devices are candidates.
#if defined(DREAM_WITH_VULKAN) || defined(DREAM_WITH_DX11) || defined(DREAM_WITH_DX9) || \
    defined(DREAM_WITH_OPENGL)
inline constexpr std::array kBackends{
#ifdef DREAM_WITH_DX11
    Backend::Direct3D11,
#endif
#ifdef DREAM_WITH_VULKAN
    Backend::Vulkan,
#endif
#ifdef DREAM_WITH_DX9
    Backend::Direct3D9Ex,
#endif
#ifdef DREAM_WITH_DX9_CLASSIC
    Backend::Direct3D9,
#endif
#ifdef DREAM_WITH_OPENGL
    Backend::OpenGL,
#endif
};
inline constexpr Backend kDefaultBackend = kBackends.front();
#endif

constexpr const char* backend_name(Backend backend) {
    switch (backend) {
        case Backend::Vulkan:
            return "Vulkan";
        case Backend::Direct3D11:
            return "Direct3D 11";
        case Backend::Direct3D9Ex:
            return "Direct3D 9Ex";
        case Backend::Direct3D9:
            return "Direct3D 9";
        case Backend::OpenGL:
            return "OpenGL 3.3";
        default:
            return "Auto";
    }
}

constexpr const char* backend_key(Backend backend) {
    switch (backend) {
        case Backend::Vulkan:
            return "vulkan";
        case Backend::Direct3D11:
            return "dx11";
        case Backend::Direct3D9Ex:
            return "dx9";
        case Backend::Direct3D9:
            return "dx9classic";
        case Backend::OpenGL:
            return "opengl";
        default:
            return "auto";
    }
}

constexpr Backend parse_backend(std::string_view key) {
    if (key == "dx9ex")
        return Backend::Direct3D9Ex;
    if (key == "gl")
        return Backend::OpenGL;
    for (auto backend : {Backend::Direct3D11, Backend::Vulkan, Backend::Direct3D9Ex,
                         Backend::Direct3D9, Backend::OpenGL})
        if (key == backend_key(backend))
            return backend;
    return Backend::Automatic;
}

constexpr bool is_d3d9(Backend backend) {
    return backend == Backend::Direct3D9Ex || backend == Backend::Direct3D9;
}

// A GL context is current on the creating thread. D3D9 and D3D9Ex must
// reset on the thread that owns their SDL window.
constexpr bool requires_window_thread(Backend backend) noexcept {
    return is_d3d9(backend) || backend == Backend::OpenGL;
}

constexpr bool supports_advanced_filters(Backend backend) {
    return backend == Backend::Vulkan || backend == Backend::Direct3D11;
}

template <std::size_t N>
constexpr auto backend_order(Backend preferred, std::array<Backend, N> order) {
    auto it = std::find(order.begin(), order.end(), preferred);
    if (it != order.end())
        std::rotate(order.begin(), it, it + 1);
    return order;
}

}  // namespace dream::render
