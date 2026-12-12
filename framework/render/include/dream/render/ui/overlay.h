#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dream/render/arcade_input.h"
#include "dream/render/backend.h"
#include "dream/render/video_options.h"
#include "dream/runtime/arcade_settings.h"
#include "dream/runtime/patch_menu.h"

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

// MAME-style overlay menu, visual fightstick input panel, MAME combo menu, pause dim & FPS HUD.
class ImGuiOverlay {
public:
    struct OverlayState {
        bool show_menu = false;
        bool dim_background = false;
        bool show_fps = false;
        double fps = 0.0;
        double speed = 0.0;
    };

    struct Actions {
        bool resume = false;
        bool restart = false;
        bool restart_renderer = false;
        bool quit = false;
        bool request_capture = false;
        bool cancel_capture = false;
        bool bindings_changed = false;
        bool crop_448p_changed = false;
        bool crop_448p_value = false;
        std::optional<VideoFilter> video_filter;
        std::optional<std::pair<std::string_view, bool>> live_patch;
        std::optional<ArcadeSettingChange> arcade_setting;
    };

    ImGuiOverlay() = default;
    ~ImGuiOverlay();
    ImGuiOverlay(const ImGuiOverlay&) = delete;
    ImGuiOverlay& operator=(const ImGuiOverlay&) = delete;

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
#ifdef DREAM_WITH_VULKAN
    bool init(Window& window);
#endif
    void destroy();
    bool ready() const noexcept { return initialized_; }

    void enqueue_sdl_event(const void* sdl_event);

    void sync_arcade_input(const ArcadeInputMap& map);
    void set_game_menu(std::string title, const std::vector<PatchMenuEntry>& entries);
    void sync_patch_value(std::string_view key, bool enabled);
    void set_arcade_settings(std::span<const ArcadeSettingEntry> entries);
    void sync_arcade_settings(std::span<const ArcadeSettingState> states);
    bool crop_448p() const;
    void set_crop_448p_locked(bool locked);
    VideoFilter video_filter() const;
    Backend preferred_backend() const noexcept { return preferred_backend_; }
    void set_active_backend(Backend backend, bool fallback) noexcept {
        active_backend_ = backend;
        backend_fallback_ = fallback;
    }
    void set_sprite_filters_available(bool available);
    void set_config_path(std::string path);
    void save_config_toml() const;
    void finish_capture(const Binding& captured, bool cancelled);
    bool capture_pending() const;
    bool handle_back();
    void reset_to_root();
    ArcadeInputMap take_arcade_input() const;

#ifndef DREAM_WITH_VULKAN
    Actions draw_overlay(const OverlayState& state);
#else
    Actions draw_overlay(VkCommandBuffer cmd, const OverlayState& state);
#endif

private:
    enum class Page {
        Main,
        Input,
        SystemInput,
        GameInput,
        ComboList,
        ComboDetail,
        Video,
        Arcade,
        Patches
    };
    static Page parent_page(Page page);

    void create_ui_context();
    void draw_contents(const OverlayState& state, Actions& actions);
    void draw_main_page(Actions& actions, float scale);
    void draw_input_page(float scale);
    void draw_video_page(Actions& actions, float scale);
    void draw_patches_page(Actions& actions, float scale);
    enum class TargetKind { None, Action, Combo };
    struct Target {
        TargetKind kind = TargetKind::None;
        int action = -1;
        int combo_player = 0;
        int combo_slot = 0;

        bool operator==(const Target& o) const noexcept {
            return kind == o.kind && action == o.action && combo_player == o.combo_player &&
                   combo_slot == o.combo_slot;
        }
    };

    void apply_mame_style();
    void apply_scaled_style(float scale);
    float update_ui_scale();
    void draw_fps_corner(float scale, double fps, double speed);
    void load_cjk_font();
    void load_config_toml();
    void load_patches_from_file(const std::string& path);

    bool is_capturing() const noexcept { return capturing_.kind != TargetKind::None; }
    void begin_or_toggle_capture(const Target& target, Actions& actions);
    void draw_system_input_page(Actions& actions, float scale);
    void draw_game_input_page(Actions& actions, float scale);
    void draw_combo_list_page(Actions& actions, float scale);
    void draw_combo_detail_page(Actions& actions, float scale);
    void draw_arcade_settings_page(Actions& actions, float scale);

    struct PatchItem {
        PatchMenuEntry menu;
        bool enabled;
    };
    struct ArcadeItem {
        ArcadeSettingEntry menu;
        ArcadeSettingState state;
        std::optional<ArcadeSettingChange> pending;
    };

    Window* window_ = nullptr;
#ifdef DREAM_WITH_VULKAN
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
#endif
    bool initialized_ = false;

    mutable std::mutex mutex_;
    std::vector<std::uint8_t> event_bytes_;
    ArcadeInputMap arcade_map_ = ArcadeInputMap::defaults();
    std::string title_;
    std::string config_path_;
    std::vector<PatchItem> patches_;
    std::vector<ArcadeItem> arcade_settings_;
    std::size_t arcade_selection_ = 0;
    std::uint64_t arcade_revision_ = 0;
    bool crop_448p_ = false;
    bool crop_448p_locked_ = false;
    VideoFilter video_filter_ = VideoFilter::Original;
    bool sprite_filters_available_ = false;
    Backend preferred_backend_ = Backend::Automatic;
    Backend active_backend_ = kDefaultBackend;
    bool backend_fallback_ = false;
    bool backend_changed_ = false;
    bool patches_dirty_notice_ = false;
    Page page_ = Page::Main;
    int player_tab_ = 0;       // 0 = 1P, 1 = 2P
    int device_tab_ = 0;       // 0 = keyboard, 1 = gamepad
    int combo_edit_slot_ = 0;  // 0..3 on the combo detail page
    Target selected_{};
    Target capturing_{};
    float current_scale_ = 0.0f;
    bool dirty_ = false;
};

}  // namespace dream::render::ui
