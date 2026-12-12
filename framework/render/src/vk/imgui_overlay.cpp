#include "dream/render/vk/imgui_overlay.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "dream/runtime/i18n.h"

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
#include <backends/imgui_impl_vulkan.h>
#endif

namespace dream::render::vk {
namespace {

constexpr int kInputMenuPage = 8;

constexpr auto kMenuBackends = [] {
    std::array<Backend, kBackends.size() + 1> options{Backend::Automatic};
    std::copy(kBackends.begin(), kBackends.end(), options.begin() + 1);
    return options;
}();

struct VideoFilterOption {
    VideoFilter mode;
    std::string_view key;
    const char* label;
};

constexpr std::array kVideoFilters{
    VideoFilterOption{VideoFilter::Original, "original", "video.filter_original"},
    VideoFilterOption{VideoFilter::LinearSoftening, "linear_softening",
                      "video.filter_linear_softening"},
    VideoFilterOption{VideoFilter::ScaleNxPlus, "scale_nx_plus", "video.filter_scale_nx_plus"},
    VideoFilterOption{VideoFilter::SpriteXbrzAuto, "sprite_xbrz_auto", "video.filter_sprite_xbrz"},
};

// Restrict the menu and the active filter without replacing a saved preference
// that can be used again when switching to a different renderer.
std::span<const VideoFilterOption> menu_filters(Backend backend, bool sprite_filters_available) {
    constexpr auto options = std::span{kVideoFilters};
    static_assert(options[0].mode == VideoFilter::Original);
    static_assert(options[1].mode == VideoFilter::LinearSoftening);
    if (!sprite_filters_available)
        return options.first<1>();
    if (!supports_advanced_filters(backend))
        return options.first<2>();
    return options;
}

std::size_t filter_index(std::span<const VideoFilterOption> options, VideoFilter preferred) {
    const auto it = std::ranges::find(options, preferred, &VideoFilterOption::mode);
    return it == options.end() ? 0 : static_cast<std::size_t>(it - options.begin());
}

int parent_page(int page) {
    switch (page) {
        case 1:
        case 2:
        case 4:
            return kInputMenuPage;
        case 5:
            return 4;
        default:
            return 0;
    }
}

void draw_centered_text(const char* text, ImVec4 color) {
    const float avail = ImGui::GetContentRegionAvail().x;
    const float text_w = ImGui::CalcTextSize(text).x;
    if (text_w < avail)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - text_w) * 0.5f);
    ImGui::TextColored(color, "%s", text);
}

bool mame_row(const char* id, const char* label, float scale, const char* right_value = nullptr,
              bool value_highlight = false, bool* out_focused = nullptr) {
    const float row_h = 24.0f * scale;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const bool clicked =
        ImGui::Selectable(id, false, ImGuiSelectableFlags_None, ImVec2(width, row_h));
    const bool focused = ImGui::IsItemFocused();
    const bool highlighted = ImGui::IsItemHovered() || focused;
    if (out_focused)
        *out_focused = focused;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (focused)
        dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                          ImGui::GetColorU32(ImGuiCol_Header));
    const float pad_x = 10.0f * scale;
    const float text_y = pos.y + (row_h - ImGui::GetTextLineHeight()) * 0.5f;
    const ImU32 left_col =
        highlighted ? IM_COL32(255, 255, 255, 255) : IM_COL32(224, 232, 245, 255);
    dl->AddText(ImVec2(pos.x + pad_x, text_y), left_col, label);

    if (right_value && *right_value) {
        const float vw = ImGui::CalcTextSize(right_value).x;
        const ImU32 val_col = value_highlight ? IM_COL32(255, 230, 96, 255)
                              : highlighted   ? IM_COL32(224, 232, 245, 255)
                                              : IM_COL32(170, 200, 240, 255);
        dl->AddText(ImVec2(pos.x + width - vw - pad_x, text_y), val_col, right_value);
    }
    return clicked;
}

std::string pretty_key_label(const Binding& b) {
    std::string s = b.label();
    if (s == "`")
        return "~";
    return s;
}

std::string binding_display(const Binding& b, bool is_capturing) {
    if (is_capturing)
        return dream::i18n::tr("ui.press_key");
    if (!b.bound())
        return dream::i18n::tr("ui.unbound");
    return pretty_key_label(b);
}

std::string format_combo_mask(std::uint8_t mask) {
    std::string out;
    for (unsigned b = 0; b < 6; ++b) {
        if (mask & (1u << b)) {
            if (!out.empty())
                out += '+';
            out += static_cast<char>('1' + b);
        }
    }
    return out;
}

std::string trim_copy(std::string_view s) {
    while (!s.empty() &&
           (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s.remove_prefix(1);
    while (!s.empty() &&
           (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return std::string(s);
}

}  // namespace

ImGuiOverlay::~ImGuiOverlay() {
    destroy();
}

#ifdef DREAM_WITH_VULKAN
bool ImGuiOverlay::init(Window& window) {
    if (initialized_)
        return true;
    window_ = &window;
    auto& ctx = window.context();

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
    init_info.RenderPass = window.render_pass();
    init_info.MinImageCount = std::max(2u, window.image_count());
    init_info.ImageCount = std::max(2u, window.image_count());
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
void ImGuiOverlay::create_ui_context() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    apply_mame_style();
    apply_scaled_style(1.0f);
    load_cjk_font();
}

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
    auto& ctx = window_->context();
    if (ctx.device())
        vkDeviceWaitIdle(ctx.device());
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
    if (pool_ && ctx.device()) {
        vkDestroyDescriptorPool(ctx.device(), pool_, nullptr);
        pool_ = VK_NULL_HANDLE;
    }
#endif
    window_ = nullptr;
}

void ImGuiOverlay::apply_mame_style() {
    ImGui::StyleColorsDark();
    ImVec4* c = ImGui::GetStyle().Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.05f, 0.08f, 0.16f, 0.94f);
    c[ImGuiCol_ChildBg] = ImVec4(0.04f, 0.06f, 0.12f, 0.55f);
    c[ImGuiCol_Border] = ImVec4(0.86f, 0.90f, 0.98f, 0.85f);
    c[ImGuiCol_Separator] = ImVec4(0.75f, 0.82f, 0.95f, 0.45f);
    c[ImGuiCol_Text] = ImVec4(0.92f, 0.95f, 1.00f, 1.00f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.62f, 0.70f, 0.84f, 1.00f);
    c[ImGuiCol_Header] = ImVec4(0.18f, 0.42f, 0.78f, 1.00f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.22f, 0.50f, 0.88f, 0.26f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.22f, 0.50f, 0.88f, 0.40f);
    c[ImGuiCol_Button] = ImVec4(0.15f, 0.22f, 0.36f, 0.90f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.22f, 0.44f, 0.78f, 0.95f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.28f, 0.56f, 0.94f, 1.00f);
    c[ImGuiCol_NavCursor] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.04f, 0.06f, 0.12f, 0.40f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.55f, 0.68f, 0.90f, 0.55f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.68f, 0.80f, 1.00f, 0.80f);
}

void ImGuiOverlay::apply_scaled_style(float scale) {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0.0f;
    s.ChildRounding = 4.0f * scale;
    s.FrameRounding = 3.0f * scale;
    s.PopupRounding = 0.0f;
    s.ScrollbarRounding = 0.0f;
    s.WindowBorderSize = std::max(1.0f, 1.5f * scale);
    s.ChildBorderSize = std::max(1.0f, 1.0f * scale);
    s.FrameBorderSize = std::max(1.0f, 1.0f * scale);
    s.WindowPadding = ImVec2(14.0f * scale, 10.0f * scale);
    s.FramePadding = ImVec2(8.0f * scale, 4.0f * scale);
    s.ItemSpacing = ImVec2(6.0f * scale, 4.0f * scale);
    s.ScrollbarSize = 8.0f * scale;
    current_scale_ = scale;
}

float ImGuiOverlay::update_ui_scale() {
    ImGuiIO& io = ImGui::GetIO();
    const float sx = io.DisplaySize.x / 640.0f;
    const float sy = io.DisplaySize.y / 480.0f;
    const float scale = std::clamp(std::min(sx, sy), 0.90f, 3.0f);
    io.FontGlobalScale = 0.5f * scale;
    if (std::abs(scale - current_scale_) > 0.01f)
        apply_scaled_style(scale);
    return scale;
}

void ImGuiOverlay::draw_fps_corner(float scale, double fps, double speed) {
    const ImGuiIO& io = ImGui::GetIO();
    const int pct_i = static_cast<int>(std::lround(std::max(0.0, speed * 100.0)));
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f/60fps %d%%", std::max(0.0, fps), pct_i);

    const float margin = 8.0f * scale;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - margin, margin), ImGuiCond_Always,
                            ImVec2(1.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * scale, 4.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.04f, 0.06f, 0.12f, 0.65f));

    constexpr ImGuiWindowFlags kHudFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing;

    if (ImGui::Begin("##FpsHud", nullptr, kHudFlags))
        ImGui::TextColored(ImVec4(1.00f, 0.95f, 0.62f, 1.00f), "%s", buf);
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

void ImGuiOverlay::load_cjk_font() {
    ImGuiIO& io = ImGui::GetIO();
    static ImVector<ImWchar> ranges;
    ranges.clear();
    ImFontGlyphRangesBuilder builder;
    builder.AddRanges(io.Fonts->GetGlyphRangesChineseFull());
    const std::string glyph_text = dream::i18n::global().collect_glyph_text();
    builder.AddText(glyph_text.c_str());
    builder.BuildRanges(&ranges);

    const char* candidates[] = {
        "C:/Windows/Fonts/msyh.ttc",   "C:/Windows/Fonts/msjh.ttc",    "C:/Windows/Fonts/msyh.ttf",
        "C:/Windows/Fonts/simhei.ttf", "C:/Windows/Fonts/segoeui.ttf",
    };
    for (const char* path : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(path, ec)) {
            if (io.Fonts->AddFontFromFileTTF(path, 30.0f, nullptr, ranges.Data))
                return;
        }
    }
    io.Fonts->AddFontDefault();
}

void ImGuiOverlay::set_config_path(std::string path) {
    std::lock_guard lock(mutex_);
    config_path_ = std::move(path);
    load_config_toml();
}

void ImGuiOverlay::set_game_menu(std::string title, const std::vector<PatchMenuEntry>& entries) {
    std::lock_guard lock(mutex_);
    title_ = std::move(title);
    patches_.clear();
    patches_.reserve(entries.size());
    for (const auto& entry : entries)
        patches_.push_back({entry, !entry.live && entry.enabled_by_default});
}

void ImGuiOverlay::sync_patch_value(std::string_view key, bool enabled) {
    std::lock_guard lock(mutex_);
    for (auto& item : patches_) {
        if (item.menu.key == key) {
            item.enabled = enabled;
            break;
        }
    }
}

void ImGuiOverlay::set_arcade_settings(std::span<const ArcadeSettingEntry> entries) {
    std::lock_guard lock(mutex_);
    arcade_settings_.clear();
    arcade_settings_.reserve(entries.size());
    for (const auto& entry : entries) arcade_settings_.push_back({entry, {}, std::nullopt});
    arcade_selection_ = 0;
}

void ImGuiOverlay::sync_arcade_settings(std::span<const ArcadeSettingState> states) {
    if (states.empty())
        return;
    std::lock_guard lock(mutex_);
    for (std::size_t i = 0; i < std::min(states.size(), arcade_settings_.size()); ++i) {
        auto& item = arcade_settings_[i];
        item.state = states[i];
        if (item.pending && item.pending->revision <= item.state.revision)
            item.pending.reset();
    }
}

bool ImGuiOverlay::capture_pending() const {
    std::lock_guard lock(mutex_);
    return is_capturing();
}

bool ImGuiOverlay::crop_448p() const {
    std::lock_guard lock(mutex_);
    return crop_448p_ && !crop_448p_locked_;
}

void ImGuiOverlay::set_crop_448p_locked(bool locked) {
    std::lock_guard lock(mutex_);
    crop_448p_locked_ = locked;
}

VideoFilter ImGuiOverlay::video_filter() const {
    std::lock_guard lock(mutex_);
    const auto options = menu_filters(active_backend_, sprite_filters_available_);
    return options[filter_index(options, video_filter_)].mode;
}

void ImGuiOverlay::set_sprite_filters_available(bool available) {
    std::lock_guard lock(mutex_);
    sprite_filters_available_ = available;
}

void ImGuiOverlay::load_patches_from_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return;
    std::string line;
    std::string section;
    PatchSettings settings;
    bool seen_video_crop = false;
    std::optional<VideoFilter> saved_filter;
    std::optional<bool> legacy_xbrz;
    bool legacy_xbrz_2x = false;
    bool legacy_scale_hq = false;
    while (std::getline(in, line)) {
        const auto hash = line.find('#');
        if (hash != std::string::npos)
            line.resize(hash);
        const std::string trimmed = trim_copy(line);
        if (trimmed.empty())
            continue;
        if (trimmed.front() == '[' && trimmed.back() == ']') {
            section = trim_copy(std::string_view(trimmed).substr(1, trimmed.size() - 2));
            continue;
        }
        const auto eq = trimmed.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = trim_copy(std::string_view(trimmed).substr(0, eq));
        const std::string v = trim_copy(std::string_view(trimmed).substr(eq + 1));
        if (section == "video") {
            if (k == "backend") {
                preferred_backend_ =
                    v.size() >= 2 && v.front() == '"' && v.back() == '"'
                        ? parse_backend(std::string_view(v).substr(1, v.size() - 2))
                        : Backend::Automatic;
            } else if (k == "crop_448p") {
                crop_448p_ = (v == "true");
                seen_video_crop = true;
            } else if (k == "filter" && v.size() >= 2 && v.front() == '"' && v.back() == '"') {
                const auto key = std::string_view(v).substr(1, v.size() - 2);
                const auto found = std::ranges::find(kVideoFilters, key, &VideoFilterOption::key);
                if (found != kVideoFilters.end())
                    saved_filter = found->mode;
                else if (key == "scale_nx_plus_3x" || key == "scale2x" || key == "scale_hq_2x")
                    saved_filter = VideoFilter::ScaleNxPlus;
                else if (key == "sprite_linear")
                    saved_filter = VideoFilter::Original;
            } else if (k == "sprite_xbrz_auto") {
                legacy_xbrz = (v == "true");
            } else if (k == "sprite_xbrz_2x") {
                legacy_xbrz_2x = (v == "true");
            } else if (k == "scale_hq_2x") {
                legacy_scale_hq = (v == "true");
            }
            continue;
        }
        if (section != "patches")
            continue;
        if (k == "crop_448p" && !seen_video_crop) {
            crop_448p_ = (v == "true");
            continue;
        }
        settings.insert_or_assign(k, v == "true");
    }
    if (saved_filter)
        video_filter_ = *saved_filter;
    else if (legacy_xbrz.value_or(legacy_xbrz_2x))
        video_filter_ = VideoFilter::SpriteXbrzAuto;
    else
        video_filter_ = legacy_scale_hq ? VideoFilter::ScaleNxPlus : VideoFilter::Original;
    for (auto& item : patches_) {
        if (!item.menu.live)
            item.enabled = item.menu.configured_value(settings).value_or(item.enabled);
    }
}

void ImGuiOverlay::load_config_toml() {
    if (config_path_.empty())
        return;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path cfg_p(config_path_);
    if (fs::is_regular_file(cfg_p, ec)) {
        std::ifstream in(cfg_p, std::ios::binary);
        if (in) {
            const std::string text((std::istreambuf_iterator<char>(in)), {});
            arcade_map_ = ArcadeInputMap::from_text(text);
        }
        load_patches_from_file(config_path_);
        dream::i18n::global().set_language(arcade_map_.language);
        arcade_map_.language = dream::i18n::global().language();
        return;
    }

    // One-time automatic migration from legacy patches.toml / bindings.txt.
    const fs::path dir = cfg_p.parent_path();
    const fs::path legacy_patches = dir / "patches.toml";
    const fs::path legacy_bindings = dir / "bindings.txt";
    bool migrated = false;
    if (fs::is_regular_file(legacy_patches, ec)) {
        load_patches_from_file(legacy_patches.string());
        migrated = true;
    }
    if (fs::is_regular_file(legacy_bindings, ec)) {
        std::ifstream in(legacy_bindings, std::ios::binary);
        if (in) {
            const std::string text((std::istreambuf_iterator<char>(in)), {});
            arcade_map_ = ArcadeInputMap::from_text(text);
            migrated = true;
        }
    }
    dream::i18n::global().set_language(arcade_map_.language);
    arcade_map_.language = dream::i18n::global().language();
    if (migrated)
        save_config_toml();
}

void ImGuiOverlay::save_config_toml() const {
    if (config_path_.empty())
        return;
    std::ofstream out(config_path_, std::ios::binary | std::ios::trunc);
    if (!out)
        return;
    out << "# Arcade configuration.\n\n";
    out << "[general]\n";
    out << "language = \"" << (arcade_map_.language.empty() ? "en" : arcade_map_.language)
        << "\"\n\n";
    out << "[video]\n";
    out << "backend = \"" << backend_key(preferred_backend_) << "\"\n";
    out << "crop_448p = " << (crop_448p_ ? "true" : "false")
        << "  # Crop top and bottom 16px overscan bars (640x448, 10:7 aspect ratio).\n";
    const auto filter = std::ranges::find(kVideoFilters, video_filter_, &VideoFilterOption::mode);
    out << "filter = \"" << filter->key << "\"\n\n";
    out << "[patches]\n";
    for (const auto& item : patches_) {
        if (item.menu.live)
            continue;
        out << item.menu.key << " = " << (item.enabled ? "true" : "false") << "  # "
            << item.menu.description << "\n";
    }
    out << "\n" << arcade_map_.to_toml_input_section();
}

void ImGuiOverlay::enqueue_sdl_event(const void* sdl_event) {
    if (!initialized_ || !sdl_event)
        return;
    std::lock_guard lock(mutex_);
    const auto* bytes = static_cast<const std::uint8_t*>(sdl_event);
    event_bytes_.insert(event_bytes_.end(), bytes, bytes + sizeof(SDL_Event));
}

void ImGuiOverlay::sync_arcade_input(const ArcadeInputMap& map) {
    std::lock_guard lock(mutex_);
    arcade_map_ = map;
}

void ImGuiOverlay::finish_capture(const Binding& captured, bool cancelled) {
    std::lock_guard lock(mutex_);
    if (!cancelled && captured.bound()) {
        const bool is_pad = captured.source != BindSource::Key;
        if (capturing_.kind == TargetKind::Action && capturing_.action >= 0 &&
            capturing_.action < static_cast<int>(kArcadeActionCount)) {
            const auto act = static_cast<ArcadeAction>(capturing_.action);
            arcade_map_.set_device_binding(act, is_pad, captured);
            if (page_ == 2)
                device_tab_ = is_pad ? 1 : 0;
            dirty_ = true;
        } else if (capturing_.kind == TargetKind::Combo && capturing_.combo_player >= 0 &&
                   capturing_.combo_player < 2 && capturing_.combo_slot >= 0 &&
                   capturing_.combo_slot < static_cast<int>(kComboSlotCount)) {
            auto& slot = arcade_map_.combos[static_cast<std::size_t>(capturing_.combo_player)]
                                           [static_cast<std::size_t>(capturing_.combo_slot)];
            if (is_pad)
                slot.pad = captured;
            else
                slot.kbd = captured;
            if (page_ == 4 || page_ == 5)
                device_tab_ = is_pad ? 1 : 0;
            dirty_ = true;
        }
    }
    if (dirty_)
        save_config_toml();
    capturing_ = {};
}

bool ImGuiOverlay::handle_back() {
    std::lock_guard lock(mutex_);
    if (page_ == 0)
        return false;
    page_ = parent_page(page_);
    selected_ = {};
    capturing_ = {};
    return true;
}

void ImGuiOverlay::reset_to_root() {
    std::lock_guard lock(mutex_);
    page_ = 0;
    selected_ = {};
    capturing_ = {};
    patches_dirty_notice_ = false;
    if (!config_path_.empty())
        load_patches_from_file(config_path_);
}

ArcadeInputMap ImGuiOverlay::take_arcade_input() const {
    std::lock_guard lock(mutex_);
    return arcade_map_;
}

void ImGuiOverlay::begin_or_toggle_capture(const Target& target, Actions& actions) {
    selected_ = target;
    if (capturing_ == target) {
        capturing_ = {};
        actions.cancel_capture = true;
    } else {
        capturing_ = target;
        actions.request_capture = true;
    }
}

void ImGuiOverlay::draw_system_input_page(Actions& actions, float scale) {
    const ImVec4 kTitleCol(1.00f, 0.88f, 0.35f, 1.00f);
    const ImVec4 kHintCol(0.68f, 0.76f, 0.90f, 0.92f);

    draw_centered_text(dream::i18n::tr("menu.sys_input"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    const ArcadeAction sys_actions[] = {
        ArcadeAction::SysMenu,    ArcadeAction::SysPause,     ArcadeAction::SysTest,
        ArcadeAction::SysService, ArcadeAction::SysToggleFps, ArcadeAction::SysScreenshot,
    };

    for (ArcadeAction act : sys_actions) {
        const Target tgt{TargetKind::Action, static_cast<int>(act), 0, 0};
        const bool is_cap = (capturing_ == tgt);

        const Binding kbd = arcade_map_.get_device_binding(act, false);
        const Binding pad = arcade_map_.get_device_binding(act, true);
        std::string val;
        if (is_cap) {
            val = dream::i18n::tr("ui.press_key");
        } else if (kbd.bound() && pad.bound()) {
            val = pretty_key_label(kbd) + " / " + pretty_key_label(pad);
        } else if (kbd.bound()) {
            val = pretty_key_label(kbd);
        } else if (pad.bound()) {
            val = pretty_key_label(pad);
        } else {
            val = dream::i18n::tr("ui.unbound");
        }

        char id[32];
        std::snprintf(id, sizeof id, "##sys_row_%u", static_cast<unsigned>(act));
        bool focused = false;
        if (mame_row(id, arcade_action_label(act), scale, val.c_str(), is_cap, &focused))
            begin_or_toggle_capture(tgt, actions);

        if (focused && !is_capturing() &&
            (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
            arcade_map_[act].clear();
            actions.bindings_changed = true;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##sys_reset", dream::i18n::tr("ui.reset_default"), scale)) {
        arcade_map_.reset_system_defaults();
        capturing_ = {};
        actions.cancel_capture = true;
        actions.bindings_changed = true;
    }
    if (mame_row("##sys_back", dream::i18n::tr("ui.back"), scale)) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        selected_ = {};
        page_ = parent_page(page_);
    }

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(
        is_capturing() ? dream::i18n::tr("ui.capture_hint") : dream::i18n::tr("ui.input_hint"),
        is_capturing() ? kTitleCol : kHintCol);
}

void ImGuiOverlay::draw_game_input_page(Actions& actions, float scale) {
    const ImVec4 kTitleCol(1.00f, 0.88f, 0.35f, 1.00f);
    const ImVec4 kHintCol(0.68f, 0.76f, 0.90f, 0.92f);

    draw_centered_text(dream::i18n::tr("menu.game_input"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    bool foc_p = false;
    const bool click_p = mame_row("##game_player", dream::i18n::tr("ui.player"), scale,
                                  player_tab_ == 0 ? "< 1P >" : "< 2P >", true, &foc_p);
    if (click_p ||
        (!is_capturing() && foc_p &&
         (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        player_tab_ = 1 - player_tab_;
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
    }

    bool foc_d = false;
    const bool click_d =
        mame_row("##game_device", dream::i18n::tr("ui.device"), scale,
                 device_tab_ == 0 ? dream::i18n::tr("ui.keyboard") : dream::i18n::tr("ui.gamepad"),
                 true, &foc_d);
    if (click_d ||
        (!is_capturing() && foc_d &&
         (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        device_tab_ = 1 - device_tab_;
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const bool is_pad = (device_tab_ == 1);
    const unsigned base =
        static_cast<unsigned>(player_tab_ == 0 ? ArcadeAction::P1Up : ArcadeAction::P2Up);
    constexpr unsigned kOrder[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 10};

    const float list_h = std::min(294.0f * scale, ImGui::GetIO().DisplaySize.y * 0.56f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    if (ImGui::BeginChild("##game_input_list", ImVec2(-1.0f, list_h), false)) {
        for (unsigned offset : kOrder) {
            const auto act = static_cast<ArcadeAction>(base + offset);
            const Target tgt{TargetKind::Action, static_cast<int>(act), 0, 0};
            const bool is_cap = (capturing_ == tgt);
            const Binding b = arcade_map_.get_device_binding(act, is_pad);
            const std::string val = binding_display(b, is_cap);

            char id[32];
            std::snprintf(id, sizeof id, "##game_row_%u", offset);
            bool focused = false;
            if (mame_row(id, arcade_action_label(act), scale, val.c_str(), is_cap, &focused)) {
                begin_or_toggle_capture(tgt, actions);
            }
            if (focused && !is_capturing() &&
                (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
                arcade_map_.clear_device_binding(act, is_pad);
                actions.bindings_changed = true;
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##game_reset", dream::i18n::tr("ui.reset_default"), scale)) {
        arcade_map_.reset_player_defaults(player_tab_, is_pad);
        capturing_ = {};
        actions.cancel_capture = true;
        actions.bindings_changed = true;
    }
    if (mame_row("##game_back", dream::i18n::tr("ui.back"), scale)) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        selected_ = {};
        page_ = parent_page(page_);
    }

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(
        is_capturing() ? dream::i18n::tr("ui.capture_hint") : dream::i18n::tr("ui.input_hint"),
        is_capturing() ? kTitleCol : kHintCol);
}

void ImGuiOverlay::draw_combo_list_page(Actions& actions, float scale) {
    const ImVec4 kTitleCol(1.00f, 0.88f, 0.35f, 1.00f);
    const ImVec4 kHintCol(0.68f, 0.76f, 0.90f, 0.92f);

    draw_centered_text(dream::i18n::tr("menu.combo_input"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    bool foc_p = false;
    const bool click_p = mame_row("##combo_player", dream::i18n::tr("ui.player"), scale,
                                  player_tab_ == 0 ? "< 1P >" : "< 2P >", true, &foc_p);
    if (click_p || (foc_p && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                              ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        player_tab_ = 1 - player_tab_;
    }

    bool foc_d = false;
    const bool click_d =
        mame_row("##combo_device", dream::i18n::tr("ui.device"), scale,
                 device_tab_ == 0 ? dream::i18n::tr("ui.keyboard") : dream::i18n::tr("ui.gamepad"),
                 true, &foc_d);
    if (click_d || (foc_d && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                              ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        device_tab_ = 1 - device_tab_;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const bool is_pad = (device_tab_ == 1);
    for (unsigned c = 0; c < kComboSlotCount; ++c) {
        auto& slot = arcade_map_.combos[static_cast<std::size_t>(player_tab_)][c];
        const Binding& cur_b = is_pad ? slot.pad : slot.kbd;
        const std::string mask_str = format_combo_mask(slot.mask);

        std::string summary;
        if (cur_b.bound() && !mask_str.empty())
            summary = pretty_key_label(cur_b) + "  [" + mask_str + "]  >";
        else if (cur_b.bound())
            summary = pretty_key_label(cur_b) + "  [" + dream::i18n::tr("ui.unset") + "]  >";
        else if (!mask_str.empty())
            summary = std::string(dream::i18n::tr("ui.unbound")) + "  [" + mask_str + "]  >";
        else
            summary = std::string(dream::i18n::tr("ui.unbound")) + "  >";

        char id[24];
        std::snprintf(id, sizeof id, "##combo_slot_%u", c);
        const std::string label = dream::i18n::format("combo.slot", {std::to_string(c + 1)});
        bool focused = false;
        if (mame_row(id, label.c_str(), scale, summary.c_str(), cur_b.bound() && !mask_str.empty(),
                     &focused)) {
            combo_edit_slot_ = static_cast<int>(c);
            selected_ = {};
            page_ = 5;
        }
        if (focused &&
            (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
            if (is_pad)
                slot.pad = Binding{};
            else
                slot.kbd = Binding{};
            if (!slot.kbd.bound() && !slot.pad.bound())
                slot.mask = 0;
            actions.bindings_changed = true;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##combo_reset", dream::i18n::tr("ui.reset_default"), scale)) {
        arcade_map_.reset_combo_defaults(player_tab_, is_pad);
        actions.bindings_changed = true;
    }
    if (mame_row("##combo_back", dream::i18n::tr("ui.back"), scale)) {
        page_ = parent_page(page_);
    }

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(dream::i18n::tr("combo.list_hint"), kHintCol);
}

void ImGuiOverlay::draw_combo_detail_page(Actions& actions, float scale) {
    const ImVec4 kTitleCol(1.00f, 0.88f, 0.35f, 1.00f);
    const ImVec4 kHintCol(0.68f, 0.76f, 0.90f, 0.92f);

    const std::string title =
        dream::i18n::format("combo.detail_title",
                            {player_tab_ == 0 ? "1P" : "2P", std::to_string(combo_edit_slot_ + 1)});
    draw_centered_text(title.c_str(), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    const bool is_pad = (device_tab_ == 1);
    auto& slot = arcade_map_.combos[static_cast<std::size_t>(player_tab_)]
                                   [static_cast<std::size_t>(combo_edit_slot_)];
    const Binding& cur_b = is_pad ? slot.pad : slot.kbd;
    const Target tgt{TargetKind::Combo, -1, player_tab_, combo_edit_slot_};
    const bool is_cap = (capturing_ == tgt);

    const std::string key_str = binding_display(cur_b, is_cap);
    bool trig_foc = false;
    if (mame_row("##combo_trig", dream::i18n::tr("combo.trigger_key"), scale, key_str.c_str(),
                 is_cap || cur_b.bound(), &trig_foc)) {
        begin_or_toggle_capture(tgt, actions);
    }
    if (trig_foc && !is_capturing() &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
        if (is_pad)
            slot.pad = Binding{};
        else
            slot.kbd = Binding{};
        actions.bindings_changed = true;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    for (unsigned b = 0; b < 6; ++b) {
        const bool on = (slot.mask & (1u << b)) != 0;
        char id[24];
        std::snprintf(id, sizeof id, "##combo_btn_%u", b);
        const std::string label = dream::i18n::format("combo.button", {std::to_string(b + 1)});
        bool foc = false;
        const bool clicked =
            mame_row(id, label.c_str(), scale,
                     on ? dream::i18n::tr("ui.on") : dream::i18n::tr("ui.off"), on, &foc);
        if (clicked || (!is_capturing() && foc &&
                        (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                         ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
            slot.mask ^= static_cast<std::uint8_t>(1u << b);
            actions.bindings_changed = true;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##combo_clear_this", dream::i18n::tr("combo.clear"), scale)) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        if (is_pad)
            slot.pad = Binding{};
        else
            slot.kbd = Binding{};
        slot.mask = 0;
        actions.bindings_changed = true;
    }
    if (mame_row("##combo_detail_back", dream::i18n::tr("ui.back"), scale)) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        selected_ = {};
        page_ = 4;
    }

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(
        is_capturing() ? dream::i18n::tr("ui.capture_hint") : dream::i18n::tr("combo.detail_hint"),
        is_capturing() ? kTitleCol : kHintCol);
}

void ImGuiOverlay::draw_arcade_settings_page(Actions& actions, float scale) {
    using dream::i18n::tr;
    draw_centered_text(tr("menu.arcade_settings"), ImVec4(1.00f, 0.88f, 0.35f, 1.00f));
    const float row_scale = scale * 0.88f;
    const char* const headings[]{"arcade.game", "arcade.system", "arcade.coin"};
    std::optional<ArcadeSettingGroup> group;
    for (std::size_t i = 0; i < arcade_settings_.size(); ++i) {
        auto& item = arcade_settings_[i];
        const auto& menu = item.menu;
        if (group != menu.group) {
            group = menu.group;
            ImGui::SeparatorText(tr(headings[static_cast<std::size_t>(*group)]));
        }
        const int value = item.pending ? item.pending->value : item.state.value;
        const bool ready = value >= menu.first && value <= menu.last;
        std::string display = "—";
        if (ready) {
            if (!menu.choices.empty())
                display =
                    tr(menu.choices[static_cast<std::size_t>((value - menu.first) / menu.step)]);
            else if (menu.format)
                display = dream::i18n::format(menu.format, {std::to_string(value)});
            else
                display = std::to_string(value);
            display = i == arcade_selection_ ? "< " + display + " >" : display + "   ";
        }

        ImGui::PushID(static_cast<int>(i));
        bool key_focus = false;
        const bool clicked =
            mame_row("##arcade", tr(menu.label), row_scale, display.c_str(), false, &key_focus);
        const bool hovered = ImGui::IsItemHovered();
        ImGui::PopID();
        if (key_focus || hovered || clicked)
            arcade_selection_ = i;
        if (!ready || actions.arcade_setting)
            continue;
        const bool previous = key_focus && ImGui::IsKeyPressed(ImGuiKey_LeftArrow, true);
        const bool next_key = key_focus && ImGui::IsKeyPressed(ImGuiKey_RightArrow, true);
        if (!clicked && !previous && !next_key)
            continue;
        int next = value + (previous ? -menu.step : menu.step);
        if (next < menu.first)
            next = menu.last;
        else if (next > menu.last)
            next = menu.first;
        const ArcadeSettingChange change{i, next, ++arcade_revision_};
        arcade_selection_ = i;
        item.pending = change;
        actions.arcade_setting = change;
    }
    ImGui::Separator();
    if (mame_row("##arcade_back", tr("ui.back"), row_scale))
        page_ = 0;
    ImGui::Separator();
    const auto& selected = arcade_settings_[arcade_selection_];
    const char* status = selected.pending           ? "arcade.saving"
                         : selected.state.failed    ? "arcade.save_failed"
                         : selected.state.value < 0 ? "arcade.loading"
                                                    : selected.menu.timing;
    draw_centered_text(tr(status), ImVec4(0.68f, 0.76f, 0.90f, 0.92f));
    draw_centered_text(tr("arcade.hint"), ImVec4(0.68f, 0.76f, 0.90f, 0.92f));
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

    const float scale = update_ui_scale();
    const ImGuiIO& io = ImGui::GetIO();

    ImGui::NewFrame();

    if (state.dim_background) {
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0.0f, 0.0f), io.DisplaySize,
                                                      IM_COL32(0, 0, 0, 128));
    }

    if (state.show_fps)
        draw_fps_corner(scale, state.fps, state.speed);

    if (state.show_menu) {
        std::lock_guard lock(mutex_);
        const float panel_w = std::min(400.0f * scale, io.DisplaySize.x * 0.94f);
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(panel_w, 0.0f), ImGuiCond_Always);
        if (page_ == 7)
            ImGui::SetNextWindowSizeConstraints(ImVec2(panel_w, 0.0f),
                                                ImVec2(panel_w, io.DisplaySize.y * 0.96f));

        constexpr ImGuiWindowFlags kFlags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize;

        const ImVec4 kTitleCol(1.00f, 0.88f, 0.35f, 1.00f);
        const ImVec4 kHintCol(0.68f, 0.76f, 0.90f, 0.92f);

        if (ImGui::Begin("##MameMenu", nullptr, kFlags)) {
            if (page_ == 0) {
                draw_centered_text(title_.c_str(), kTitleCol);
                ImGui::Separator();
                ImGui::Spacing();

                if (mame_row("##input", dream::i18n::tr("menu.input"), scale, ">")) {
                    selected_ = {};
                    page_ = kInputMenuPage;
                }
                if (mame_row("##video", dream::i18n::tr("menu.video"), scale, ">"))
                    page_ = 6;
                if (!arcade_settings_.empty() &&
                    mame_row("##arcade_settings", dream::i18n::tr("menu.arcade_settings"), scale,
                             ">")) {
                    selected_ = {};
                    page_ = 7;
                }
                if (mame_row("##patches", dream::i18n::tr("menu.patches"), scale, ">")) {
                    if (!config_path_.empty())
                        load_patches_from_file(config_path_);
                    page_ = 3;
                }

                const std::string lang_val =
                    "< " + std::string(dream::i18n::global().language_name()) + " >";
                bool foc_lang = false;
                const bool click_lang = mame_row("##language", dream::i18n::tr("menu.language"),
                                                 scale, lang_val.c_str(), false, &foc_lang);
                const bool prev_lang = foc_lang && ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
                const bool next_lang =
                    click_lang || (foc_lang && ImGui::IsKeyPressed(ImGuiKey_RightArrow));
                if (next_lang || prev_lang) {
                    dream::i18n::global().cycle_language(prev_lang ? -1 : 1);
                    arcade_map_.language = dream::i18n::global().language();
                    save_config_toml();
                    actions.bindings_changed = true;
                }

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                if (mame_row("##resume", dream::i18n::tr("menu.resume"), scale))
                    actions.resume = true;
                if (mame_row("##restart", dream::i18n::tr("menu.restart"), scale))
                    actions.restart = true;
                if (mame_row("##exit", dream::i18n::tr("menu.exit"), scale))
                    actions.quit = true;

                ImGui::Spacing();
                ImGui::Separator();
                draw_centered_text(dream::i18n::tr("menu.main_hint"), kHintCol);
            } else if (page_ == kInputMenuPage) {
                draw_centered_text(dream::i18n::tr("menu.input"), kTitleCol);
                ImGui::Separator();
                ImGui::Spacing();

                if (mame_row("##sys_input", dream::i18n::tr("menu.sys_input"), scale, ">"))
                    page_ = 1;
                if (mame_row("##game_input", dream::i18n::tr("menu.game_input"), scale, ">"))
                    page_ = 2;
                if (mame_row("##combo_input", dream::i18n::tr("menu.combo_input"), scale, ">"))
                    page_ = 4;

                ImGui::Spacing();
                ImGui::Separator();
                if (mame_row("##input_back", dream::i18n::tr("ui.back"), scale))
                    page_ = parent_page(page_);
            } else if (page_ == 1) {
                draw_system_input_page(actions, scale);
            } else if (page_ == 2) {
                draw_game_input_page(actions, scale);
            } else if (page_ == 3) {
                draw_centered_text(dream::i18n::tr("menu.patches"), kTitleCol);
                ImGui::Separator();
                ImGui::Spacing();

                for (std::size_t i = 0; i < patches_.size(); ++i) {
                    char id[32];
                    std::snprintf(id, sizeof id, "##patch_%zu", i);
                    bool foc = false;
                    const bool clicked = mame_row(
                        id, dream::i18n::tr(patches_[i].menu.label), scale,
                        patches_[i].enabled ? dream::i18n::tr("ui.on") : dream::i18n::tr("ui.off"),
                        patches_[i].enabled, &foc);
                    if (clicked || (foc && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                                            ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
                        const bool enabled = !patches_[i].enabled;
                        if (patches_[i].menu.live) {
                            actions.live_patch.emplace(patches_[i].menu.key, enabled);
                        } else {
                            patches_[i].enabled = enabled;
                            save_config_toml();
                            patches_dirty_notice_ = true;
                        }
                    }
                }

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                if (mame_row("##back3", dream::i18n::tr("ui.back"), scale))
                    page_ = 0;

                ImGui::Spacing();
                ImGui::Separator();
                draw_centered_text(patches_dirty_notice_ ? dream::i18n::tr("patch.saved_notice")
                                                         : dream::i18n::tr("patch.hint"),
                                   patches_dirty_notice_ ? kTitleCol : kHintCol);
            } else if (page_ == 4) {
                draw_combo_list_page(actions, scale);
            } else if (page_ == 5) {
                draw_combo_detail_page(actions, scale);
            } else if (page_ == 7) {
                draw_arcade_settings_page(actions, scale);
            } else if (page_ == 6) {
                draw_centered_text(dream::i18n::tr("menu.video"), kTitleCol);
                ImGui::Separator();
                ImGui::Spacing();

                if constexpr (kBackends.size() > 1) {
                    const auto label = preferred_backend_ == Backend::Automatic
                                           ? dream::i18n::tr("video.backend_auto")
                                           : backend_name(preferred_backend_);
                    bool backend_focused = false;
                    const bool backend_clicked =
                        mame_row("##video_backend", dream::i18n::tr("video.backend"), scale, label,
                                 true, &backend_focused);
                    const bool backend_left =
                        backend_focused && ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
                    if (backend_clicked || backend_left ||
                        (backend_focused && ImGui::IsKeyPressed(ImGuiKey_RightArrow))) {
                        const auto found = std::ranges::find(kMenuBackends, preferred_backend_);
                        const auto count = kMenuBackends.size();
                        const auto current =
                            static_cast<std::size_t>(found - kMenuBackends.begin());
                        preferred_backend_ =
                            kMenuBackends[(current + (backend_left ? count - 1 : 1)) % count];
                        backend_changed_ = true;
                        save_config_toml();
                    }
                    ImGui::BeginDisabled();
                    mame_row("##active_backend", dream::i18n::tr("video.backend_active"), scale,
                             backend_name(active_backend_));
                    ImGui::EndDisabled();
                    if (backend_fallback_)
                        draw_centered_text(dream::i18n::tr("video.backend_fallback"), kHintCol);
                    if (backend_changed_ &&
                        mame_row("##apply_backend", dream::i18n::tr("video.backend_restart"),
                                 scale))
                        actions.restart_renderer = true;
                }
                const auto options = menu_filters(active_backend_, sprite_filters_available_);
                const auto index = filter_index(options, video_filter_);
                bool foc_filter = false;
                ImGui::BeginDisabled(!sprite_filters_available_);
                const bool click_filter = mame_row(
                    "##video_filter", dream::i18n::tr("video.filter"), scale,
                    dream::i18n::tr(options[index].label), sprite_filters_available_, &foc_filter);
                ImGui::EndDisabled();
                const bool left_filter = foc_filter && ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
                if (sprite_filters_available_ &&
                    (click_filter || left_filter ||
                     (foc_filter && ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
                    const auto count = options.size();
                    const auto next = (index + (left_filter ? count - 1 : 1)) % count;
                    video_filter_ = options[next].mode;
                    save_config_toml();
                    actions.video_filter = video_filter_;
                }

                bool foc_crop = false;
                ImGui::BeginDisabled(crop_448p_locked_);
                const bool click_crop =
                    mame_row("##video_crop_448p", dream::i18n::tr("video.crop_448p"), scale,
                             crop_448p_locked_ ? dream::i18n::tr("video.crop_448p_locked")
                             : crop_448p_      ? dream::i18n::tr("ui.on")
                                               : dream::i18n::tr("ui.off"),
                             crop_448p_ && !crop_448p_locked_, &foc_crop);
                ImGui::EndDisabled();
                if (!crop_448p_locked_ &&
                    (click_crop || (foc_crop && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                                                 ImGui::IsKeyPressed(ImGuiKey_RightArrow))))) {
                    crop_448p_ = !crop_448p_;
                    save_config_toml();
                    actions.crop_448p_changed = true;
                    actions.crop_448p_value = crop_448p_;
                }

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();

                if (mame_row("##back6", dream::i18n::tr("ui.back"), scale))
                    page_ = 0;

                ImGui::Spacing();
                ImGui::Separator();
                draw_centered_text(dream::i18n::tr("video.hint"), kHintCol);
            }
            if (actions.bindings_changed)
                save_config_toml();
        }
        ImGui::End();
    }

    ImGui::Render();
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

}  // namespace dream::render::vk
