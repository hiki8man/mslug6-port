#pragma once

namespace dream::render {

enum class Backend { Automatic, Vulkan, Direct3D11 };

#if defined(DREAM_WITH_DX11) && !defined(DREAM_WITH_VULKAN)
inline constexpr Backend kDefaultBackend = Backend::Direct3D11;
#else
inline constexpr Backend kDefaultBackend = Backend::Vulkan;
#endif

constexpr const char* backend_name(Backend backend) {
    switch (backend) {
        case Backend::Vulkan:
            return "Vulkan";
        case Backend::Direct3D11:
            return "Direct3D 11";
        default:
            return "Auto";
    }
}

}  // namespace dream::render
