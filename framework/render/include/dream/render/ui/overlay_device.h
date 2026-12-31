#pragma once

#include <memory>

#include "dream/render/ui/overlay.h"

#ifdef DREAM_WITH_DX11
struct ID3D11Device;
struct ID3D11DeviceContext;
#endif
#ifdef DREAM_WITH_DX9
struct IDirect3DDevice9;
#endif
#ifdef DREAM_WITH_VULKAN
#include <vulkan/vulkan.h>
#endif

namespace dream::render {
class Window;
}

namespace dream::render::ui {

class MenuFont;

// Lives inside a graphics device. Tear down ImGui's driver bindings while that
// device and its window are still valid. Menu state belongs to the caller.
class OverlayDevice {
public:
    explicit OverlayDevice(ImGuiOverlay& menu);
    ~OverlayDevice();
    OverlayDevice(const OverlayDevice&) = delete;
    OverlayDevice& operator=(const OverlayDevice&) = delete;

#ifdef DREAM_WITH_DX11
    bool init(Window& window, ID3D11Device* device, ID3D11DeviceContext* context);
#endif
#ifdef DREAM_WITH_DX9
    bool init_dx9(Window& window, IDirect3DDevice9* device);
#endif
#ifdef DREAM_WITH_DX9_CLASSIC
    void before_dx9_reset();
    bool after_dx9_reset();
#endif
#ifdef DREAM_WITH_OPENGL
    bool init_opengl(Window& window);
#endif
    using Actions = ImGuiOverlay::Actions;
    using OverlayState = ImGuiOverlay::OverlayState;
#ifdef DREAM_WITH_VULKAN
    bool init(Window& window);
    Actions draw_overlay(const OverlayState& state, VkCommandBuffer cmd = VK_NULL_HANDLE);
#else
    Actions draw_overlay(const OverlayState& state);
#endif

private:
    void create_ui_context();
    bool finish_init();
    bool refresh_font();
    void destroy();
    ImGuiOverlay& menu_;
    std::unique_ptr<MenuFont> font_;
    Window* window_ = nullptr;
#ifdef DREAM_WITH_VULKAN
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
#endif
    bool initialized_ = false;
};
}  // namespace dream::render::ui
