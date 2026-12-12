#include <algorithm>
#include <cstring>

#include "dream/render/ui/overlay.h"
#include "dream/render/window.h"

#include <SDL3/SDL.h>
#include <backends/imgui_impl_sdl3.h>
#include <imgui.h>
#ifdef DREAM_WITH_DX11
#include <backends/imgui_impl_dx11.h>
#endif
#ifdef DREAM_WITH_DX9
#include <backends/imgui_impl_dx9.h>
#endif
#ifdef DREAM_WITH_OPENGL
#include <backends/imgui_impl_opengl3.h>
#endif
#ifdef DREAM_WITH_VULKAN
#include "dream/render/vk/swapchain.h"

#include <backends/imgui_impl_vulkan.h>
#endif

namespace dream::render::ui {

ImGuiOverlay::~ImGuiOverlay() {
    destroy();
}

#ifdef DREAM_WITH_VULKAN
bool ImGuiOverlay::init(Window& window) {
    if (initialized_)
        return true;
    window_ = &window;
    auto& ctx = window.vulkan().context();

    VkDescriptorPoolSize pool_sizes[] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16},
    };
    VkDescriptorPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pool_info.maxSets = 16;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = pool_sizes;
    if (vkCreateDescriptorPool(ctx.device(), &pool_info, nullptr, &pool_) != VK_SUCCESS)
        return false;

    create_ui_context();

    if (!ImGui_ImplSDL3_InitForVulkan(window.sdl_window())) {
        destroy();
        return false;
    }

    ImGui_ImplVulkan_InitInfo init_info{};
    init_info.Instance = ctx.instance();
    init_info.PhysicalDevice = ctx.physical_device();
    init_info.Device = ctx.device();
    init_info.QueueFamily = ctx.queue_family();
    init_info.Queue = ctx.queue();
    init_info.DescriptorPool = pool_;
    init_info.RenderPass = window.vulkan().render_pass();
    init_info.MinImageCount = std::max(2u, window.vulkan().image_count());
    init_info.ImageCount = std::max(2u, window.vulkan().image_count());
    init_info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;

    if (!ImGui_ImplVulkan_Init(&init_info)) {
        destroy();
        return false;
    }
    initialized_ = true;
    if (!ImGui_ImplVulkan_CreateFontsTexture()) {
        destroy();
        return false;
    }
    return true;
}

#endif

#ifdef DREAM_WITH_DX11
bool ImGuiOverlay::init(Window& window, ID3D11Device* device, ID3D11DeviceContext* context) {
    window_ = &window;
    create_ui_context();
    if (!ImGui_ImplSDL3_InitForD3D(window.sdl_window()) || !ImGui_ImplDX11_Init(device, context) ||
        !ImGui_ImplDX11_CreateDeviceObjects()) {
        destroy();
        return false;
    }
    initialized_ = true;
    return true;
}
#endif

#ifdef DREAM_WITH_DX9
bool ImGuiOverlay::init_dx9(Window& window, IDirect3DDevice9* device) {
    window_ = &window;
    create_ui_context();
    if (!device || !ImGui_ImplSDL3_InitForD3D(window.sdl_window()) || !ImGui_ImplDX9_Init(device) ||
        !ImGui_ImplDX9_CreateDeviceObjects()) {
        destroy();
        return false;
    }
    initialized_ = true;
    return true;
}
#endif

#ifdef DREAM_WITH_OPENGL
bool ImGuiOverlay::init_opengl(Window& window) {
    window_ = &window;
    create_ui_context();
    const auto context = SDL_GL_GetCurrentContext();
    if (!context || !ImGui_ImplSDL3_InitForOpenGL(window.sdl_window(), context) ||
        !ImGui_ImplOpenGL3_Init("#version 330 core") || !ImGui_ImplOpenGL3_CreateDeviceObjects()) {
        destroy();
        return false;
    }
    initialized_ = true;
    return true;
}
#endif

#ifdef DREAM_WITH_DX9_CLASSIC
void ImGuiOverlay::before_dx9_reset() {
    ImGui_ImplDX9_InvalidateDeviceObjects();
}

bool ImGuiOverlay::after_dx9_reset() {
    return ImGui_ImplDX9_CreateDeviceObjects();
}
#endif

void ImGuiOverlay::destroy() {
    if (!window_)
        return;
#ifdef DREAM_WITH_VULKAN
    const VkDevice device =
        window_->has_vulkan() ? window_->vulkan().context().device() : VK_NULL_HANDLE;
    if (device)
        vkDeviceWaitIdle(device);
#endif
    if (ImGui::GetCurrentContext()) {
        const auto& io = ImGui::GetIO();
        if (io.BackendRendererUserData) {
#ifdef DREAM_WITH_DX11
            if (window_->backend() == Backend::Direct3D11)
                ImGui_ImplDX11_Shutdown();
#endif
#ifdef DREAM_WITH_DX9
            if (is_d3d9(window_->backend()))
                ImGui_ImplDX9_Shutdown();
#endif
#ifdef DREAM_WITH_OPENGL
            if (window_->backend() == Backend::OpenGL)
                ImGui_ImplOpenGL3_Shutdown();
#endif
#ifdef DREAM_WITH_VULKAN
            if (window_->backend() == Backend::Vulkan)
                ImGui_ImplVulkan_Shutdown();
#endif
        }
        if (io.BackendPlatformUserData)
            ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
    }
    initialized_ = false;
#ifdef DREAM_WITH_VULKAN
    if (pool_ && device) {
        vkDestroyDescriptorPool(device, pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
    }
#endif
    window_ = nullptr;
}

void ImGuiOverlay::enqueue_sdl_event(const void* sdl_event) {
    if (!initialized_ || !sdl_event)
        return;
    std::lock_guard lock(mutex_);
    const auto* bytes = static_cast<const std::uint8_t*>(sdl_event);
    event_bytes_.insert(event_bytes_.end(), bytes, bytes + sizeof(SDL_Event));
}

#ifndef DREAM_WITH_VULKAN
ImGuiOverlay::Actions ImGuiOverlay::draw_overlay(const OverlayState& state) {
#else
ImGuiOverlay::Actions ImGuiOverlay::draw_overlay(VkCommandBuffer cmd, const OverlayState& state) {
#endif
    Actions actions{};
    if (!initialized_)
        return actions;
    if (!state.show_menu && !state.dim_background && !state.show_fps)
        return actions;

    std::vector<std::uint8_t> raw;
    {
        std::lock_guard lock(mutex_);
        if (state.show_menu)
            raw.swap(event_bytes_);
        else
            event_bytes_.clear();
        if (dirty_) {
            actions.bindings_changed = true;
            dirty_ = false;
        }
    }
    for (std::size_t off = 0; off + sizeof(SDL_Event) <= raw.size(); off += sizeof(SDL_Event)) {
        SDL_Event ev;
        std::memcpy(&ev, raw.data() + off, sizeof(SDL_Event));
        ImGui_ImplSDL3_ProcessEvent(&ev);
    }

#ifdef DREAM_WITH_DX11
    if (window_->backend() == Backend::Direct3D11)
        ImGui_ImplDX11_NewFrame();
#endif
#ifdef DREAM_WITH_DX9
    if (is_d3d9(window_->backend()))
        ImGui_ImplDX9_NewFrame();
#endif
#ifdef DREAM_WITH_OPENGL
    if (window_->backend() == Backend::OpenGL)
        ImGui_ImplOpenGL3_NewFrame();
#endif
#ifdef DREAM_WITH_VULKAN
    if (window_->backend() == Backend::Vulkan)
        ImGui_ImplVulkan_NewFrame();
#endif
    ImGui_ImplSDL3_NewFrame();

    draw_contents(state, actions);

#ifdef DREAM_WITH_DX11
    if (window_->backend() == Backend::Direct3D11)
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
#endif
#ifdef DREAM_WITH_DX9
    if (is_d3d9(window_->backend()))
        ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
#endif
#ifdef DREAM_WITH_OPENGL
    if (window_->backend() == Backend::OpenGL)
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
#endif
#ifdef DREAM_WITH_VULKAN
    if (window_->backend() == Backend::Vulkan)
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
#endif
    return actions;
}

}  // namespace dream::render::ui
