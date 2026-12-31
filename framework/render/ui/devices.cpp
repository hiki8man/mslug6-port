#include <algorithm>
#include <cstring>
#include <filesystem>

#include "dream/render/ui/overlay_device.h"
#include "dream/render/window.h"
#include "dream/runtime/i18n.h"

#include "menu_font.h"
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

OverlayDevice::OverlayDevice(ImGuiOverlay& menu) : menu_(menu) {}

OverlayDevice::~OverlayDevice() {
    destroy();
}

void MenuFont::install(ImFontAtlas& atlas, std::span<const char* const> candidates) {
    glyphs_.AddRanges(atlas.GetGlyphRangesDefault());
    glyphs_.AddText(i18n::global().collect_glyph_text().c_str());
    glyphs_.AddText("×○□△↑↓←→…–—「」【】（），。！？：、");
    glyphs_.BuildRanges(&ranges_);

    for (const char* path : candidates) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec))
            continue;
        if (atlas.AddFontFromFileTTF(path, 30.0f, nullptr, ranges_.Data) && atlas.Build())
            return;
        atlas.Clear();
    }
    atlas.AddFontDefault();
    ranges_.clear();
}

void MenuFont::request(const char* text) {
    // Bound external labels (e.g. hotplugged USB device names). Once a glyph has
    // been requested, even a missing glyph must never force another rebuild.
    if (!text || ranges_.empty())
        return;
    while (*text && additions_ < 1024) {
        const auto cp = SDL_StepUTF8(&text, nullptr);
        if (cp < 0x100 || cp > IM_UNICODE_CODEPOINT_MAX || cp == 0xfffd || glyphs_.GetBit(cp))
            continue;
        glyphs_.AddChar(static_cast<ImWchar>(cp));
        ++additions_;
        changed_ = true;
    }
}

bool MenuFont::prepare_upload(ImFontAtlas& atlas) {
    if (!changed_ || atlas.Sources.Size != 1 || atlas.Sources[0].GlyphRanges != ranges_.Data)
        return false;
    ranges_.resize(0);
    glyphs_.BuildRanges(&ranges_);
    atlas.Sources[0].GlyphRanges = ranges_.Data;
    atlas.ClearTexData();
    changed_ = false;
    return true;
}

void OverlayDevice::create_ui_context() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    // MenuNavigation owns keyboard and controller focus on each page.
    menu_.apply_mame_style();
    menu_.apply_scaled_style(1.0f);
    constexpr const char* candidates[] = {
        "C:/Windows/Fonts/msyh.ttc",   "C:/Windows/Fonts/msjh.ttc",    "C:/Windows/Fonts/msyh.ttf",
        "C:/Windows/Fonts/simhei.ttf", "C:/Windows/Fonts/segoeui.ttf",
    };
    font_ = std::make_unique<MenuFont>();
    font_->install(*io.Fonts, candidates);
}

bool OverlayDevice::finish_init() {
    auto& atlas = *ImGui::GetIO().Fonts;
    if (!atlas.TexID) {
        destroy();
        return false;
    }
    // Keep font bytes, glyph metrics and ranges so a device reset can rebuild the pixels.
    atlas.ClearTexData();
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);
    initialized_ = true;
    return true;
}

#ifdef DREAM_WITH_VULKAN
bool OverlayDevice::init(Window& window) {
    if (initialized_)
        return true;
    if (!window.has_vulkan())
        return false;
    window_ = &window;
    auto& swapchain = window.vulkan();
    auto& ctx = swapchain.context();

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
    init_info.RenderPass = swapchain.render_pass();
    init_info.MinImageCount = std::max(2u, swapchain.image_count());
    init_info.ImageCount = std::max(2u, swapchain.image_count());
    init_info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;

    if (!ImGui_ImplVulkan_Init(&init_info)) {
        destroy();
        return false;
    }
    if (!ImGui_ImplVulkan_CreateFontsTexture()) {
        destroy();
        return false;
    }
    return finish_init();
}

#endif

#ifdef DREAM_WITH_DX11
bool OverlayDevice::init(Window& window, ID3D11Device* device, ID3D11DeviceContext* context) {
    window_ = &window;
    create_ui_context();
    if (!ImGui_ImplSDL3_InitForD3D(window.sdl_window()) || !ImGui_ImplDX11_Init(device, context) ||
        !ImGui_ImplDX11_CreateDeviceObjects()) {
        destroy();
        return false;
    }
    return finish_init();
}
#endif

#ifdef DREAM_WITH_DX9
bool OverlayDevice::init_dx9(Window& window, IDirect3DDevice9* device) {
    window_ = &window;
    create_ui_context();
    if (!device || !ImGui_ImplSDL3_InitForD3D(window.sdl_window()) || !ImGui_ImplDX9_Init(device) ||
        !ImGui_ImplDX9_CreateDeviceObjects()) {
        destroy();
        return false;
    }
    return finish_init();
}
#endif

#ifdef DREAM_WITH_OPENGL
bool OverlayDevice::init_opengl(Window& window) {
    window_ = &window;
    create_ui_context();
    const auto context = SDL_GL_GetCurrentContext();
    if (!context || !ImGui_ImplSDL3_InitForOpenGL(window.sdl_window(), context) ||
        !ImGui_ImplOpenGL3_Init("#version 330 core") || !ImGui_ImplOpenGL3_CreateDeviceObjects()) {
        destroy();
        return false;
    }
    return finish_init();
}
#endif

#ifdef DREAM_WITH_DX9_CLASSIC
void OverlayDevice::before_dx9_reset() {
    ImGui_ImplDX9_InvalidateDeviceObjects();
}

bool OverlayDevice::after_dx9_reset() {
    if (!ImGui_ImplDX9_CreateDeviceObjects())
        return false;
    ImGui::GetIO().Fonts->ClearTexData();
    return true;
}
#endif

bool OverlayDevice::refresh_font() {
    // The render thread owns ImGui. Don't hold the input mutex across a GPU upload.
    {
        std::lock_guard lock(menu_.mutex_);
        font_->request(menu_.title_.c_str());
        for (const auto& label : menu_.slot_labels_) font_->request(label.c_str());
        for (const auto& name : menu_.arcade_map_.selected_name) font_->request(name.c_str());
        for (const auto& device : menu_.devices_) {
            font_->request(device.name.c_str());
            for (const auto& label : device.labels) font_->request(label.second.c_str());
        }
    }
    auto& atlas = *ImGui::GetIO().Fonts;
    if (!font_->prepare_upload(atlas) && atlas.TexID)
        return true;
    bool uploaded = false;
#ifdef DREAM_WITH_DX11
    if (window_->backend() == Backend::Direct3D11)
        uploaded = ImGui_ImplDX11_CreateDeviceObjects();
#endif
#ifdef DREAM_WITH_DX9
    if (is_d3d9(window_->backend())) {
        ImGui_ImplDX9_InvalidateDeviceObjects();
        uploaded = ImGui_ImplDX9_CreateDeviceObjects();
    }
#endif
#ifdef DREAM_WITH_OPENGL
    if (window_->backend() == Backend::OpenGL) {
        ImGui_ImplOpenGL3_DestroyFontsTexture();
        uploaded = ImGui_ImplOpenGL3_CreateFontsTexture();
    }
#endif
#ifdef DREAM_WITH_VULKAN
    if (window_->backend() == Backend::Vulkan)
        uploaded = ImGui_ImplVulkan_CreateFontsTexture();
#endif
    if (!uploaded || !atlas.TexID)
        return false;
    atlas.ClearTexData();
    return true;
}

void OverlayDevice::destroy() {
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
    font_.reset();
    initialized_ = false;
#ifdef DREAM_WITH_VULKAN
    if (pool_ && device)
        vkDestroyDescriptorPool(device, pool_, nullptr);
    pool_ = VK_NULL_HANDLE;
#endif
    window_ = nullptr;
}

void ImGuiOverlay::enqueue_sdl_event(const void* sdl_event) {
    if (!sdl_event)
        return;
    std::lock_guard lock(mutex_);
    const auto& ev = *static_cast<const SDL_Event*>(sdl_event);
    if ((ev.type == SDL_EVENT_KEY_DOWN && ev.key.repeat) ||
        (is_capturing() && ev.type != SDL_EVENT_WINDOW_FOCUS_LOST))
        return;
    const auto* bytes = static_cast<const std::uint8_t*>(sdl_event);
    event_bytes_.insert(event_bytes_.end(), bytes, bytes + sizeof(SDL_Event));
}

void ImGuiOverlay::process_events(bool visible) {
    std::vector<std::uint8_t> raw;
    {
        std::lock_guard lock(mutex_);
        if (visible)
            raw.swap(event_bytes_);
        else
            event_bytes_.clear();
        if (visible && reset_menu_input_) {
            // Keys released while the menu was closed never reached ImGui.
            // Clear stale state on its owning thread, before replaying fresh events.
            ImGui::GetIO().ClearEventsQueue();
            ImGui::GetIO().ClearInputKeys();
            ImGui::GetIO().ClearInputMouse();
            reset_menu_input_ = false;
        }
    }
    for (std::size_t off = 0; off + sizeof(SDL_Event) <= raw.size(); off += sizeof(SDL_Event)) {
        SDL_Event ev;
        std::memcpy(&ev, raw.data() + off, sizeof(SDL_Event));
        ImGui_ImplSDL3_ProcessEvent(&ev);
    }
}

#ifndef DREAM_WITH_VULKAN
OverlayDevice::Actions OverlayDevice::draw_overlay(const OverlayState& state) {
#else
OverlayDevice::Actions OverlayDevice::draw_overlay(const OverlayState& state, VkCommandBuffer cmd) {
#endif
    Actions actions{};
    if (!initialized_)
        return actions;
    if (!state.show_menu && !state.dim_background && !state.show_fps && !state.notice_key)
        return actions;
    if ((state.show_menu || !ImGui::GetIO().Fonts->TexID) && !refresh_font())
        return actions;

    menu_.process_events(state.show_menu);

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

    menu_.draw_contents(state, actions);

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
