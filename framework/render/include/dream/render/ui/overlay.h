#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dream/log.h"
#include "dream/render/arcade_input.h"
#include "dream/render/backend.h"
#include "dream/render/presentation.h"
#include "dream/render/ui/navigation.h"
#include "dream/render/video_options.h"
#include "dream/runtime/arcade_settings.h"
#include "dream/runtime/audio_levels.h"
#include "dream/runtime/patch_menu.h"

#include "input/device.h"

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
        const char* notice_key = nullptr;
        unsigned notice_slot = 0;
    };

    struct Actions {
        bool resume = false;
        bool open_lobby = false;
        bool restart = false;
        bool restart_renderer = false;
        bool quit = false;
        bool request_capture = false;
        bool cancel_capture = false;
        bool bindings_changed = false;
        bool presentation_changed = false;
        // A save or load always carries its target. A number alone just selects it.
        unsigned select_slot = 0;
        bool save_slot = false;
        bool load_slot = false;
        std::optional<VideoFilter> video_filter;
        std::optional<std::pair<std::string_view, int>> live_patch;
        std::optional<ArcadeSettingChange> arcade_setting;
    };

    ImGuiOverlay() = default;
    ImGuiOverlay(const ImGuiOverlay&) = delete;
    ImGuiOverlay& operator=(const ImGuiOverlay&) = delete;

    void enqueue_sdl_event(const void* sdl_event);

    void sync_arcade_input(const ArcadeInputMap& map);
    void sync_slots(unsigned current, const std::array<std::string, 9>& labels);
    void sync_devices(const std::vector<input::DeviceInfo>& devices);
    std::string capture_device() const;
    void set_game_menu(std::string title, const std::vector<PatchMenuEntry>& entries);
    void set_lobby_available(bool available);
    // Configure before the first frame. A custom menu owns its ImGui windows.
    void set_custom_menu(std::function<void(float)> draw);
    // Call before set_config_path to suppress legacy preference migration too.
    void set_match_mode(bool crop_enabled = false);
    void sync_patch_value(std::string_view key, int value);
    void set_arcade_settings(std::span<const ArcadeSettingEntry> entries);
    void sync_arcade_settings(std::span<const ArcadeSettingState> states);
    PresentationOptions presentation() const;
    void set_crop(VerticalCrop crop);
    void set_crop_locked(bool locked);
    VideoFilter video_filter() const;
    VideoFilter fallback_video_filter(VideoFilter failed) const;
    AudioLevels audio_levels() const;
    void set_audio_menu(AudioMenu menu);
    Backend preferred_backend() const noexcept { return preferred_backend_; }
    void set_active_backend(Backend backend, bool fallback) noexcept {
        active_backend_ = backend;
        backend_fallback_ = fallback;
    }
    void set_video_filters(VideoFilterProfile profile, bool available);
    void set_config_path(std::string path);
    void save_config_toml() const;
    void finish_capture(const Binding& captured, bool cancelled);
    bool capture_pending() const;
    bool handle_back();
    void reopen_menu();
    ArcadeInputMap take_arcade_input() const;

private:
    friend class OverlayDevice;
    friend struct MenuTest;
    enum class Page {
        Main,
        Input,
        SystemInput,
        GameInput,
        ComboList,
        ComboDetail,
        Video,
        Audio,
        More,
        Arcade,
        Patches,
        Cheats,
        States,
        Choices
    };
    static Page parent_page(Page page);
    struct Choices {
        std::uint32_t owner;
        std::string title;
        std::vector<std::string> labels;
        int current;
        int answer = -1;
    };
    MenuNavigation& nav() { return navigation_[static_cast<std::size_t>(*last_drawn_page_)]; }
    void reset_input();
    void process_events(bool visible);
    std::optional<int> option_row(const char* id, const char* label, float scale,
                                  const MenuOption& option, int current);
    std::optional<bool> toggle_row(const char* id, const char* label, float scale, bool current,
                                   bool initial = false);
    std::optional<int> choice_row(const char* id, const char* label, float scale,
                                  const std::vector<std::string>& options, int current,
                                  int initial = 0, bool enabled = true,
                                  const char* display = nullptr);
    void draw_choices(float scale);

    void draw_contents(const OverlayState& state, Actions& actions);
    void draw_main_page(Actions& actions, float scale);
    void draw_more_page(Actions& actions, float scale);
    void draw_language_row(Actions& actions, float scale);
    void draw_states_page(Actions& actions, float scale);
    void draw_input_page(float scale);
    void draw_video_page(Actions& actions, float scale);
    void draw_audio_page(float scale);
    void draw_patches_page(Actions& actions, float scale, PatchPage group);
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
    void load_config_toml();
    void load_patches_from_file(const std::string& path);

    bool is_capturing() const noexcept { return capturing_.kind != TargetKind::None; }
    const input::DeviceInfo* active_device(int slot) const;
    bool device_available(int slot) const;
    void draw_device_selector(Actions& actions, float scale, bool system);
    void draw_binding_row(ArcadeAction action, int slot, Actions& actions, float scale);
    void begin_or_toggle_capture(const Target& target, Actions& actions);
    void draw_system_input_page(Actions& actions, float scale);
    void draw_game_input_page(Actions& actions, float scale);
    void draw_combo_list_page(Actions& actions, float scale);
    void draw_combo_detail_page(Actions& actions, float scale);
    void draw_arcade_settings_page(Actions& actions, float scale);

    struct PatchItem {
        PatchMenuEntry menu;
        int value;
    };
    struct ArcadeItem {
        ArcadeSettingEntry menu;
        ArcadeSettingState state;
        std::optional<ArcadeSettingChange> pending;
    };

    mutable std::mutex mutex_;
    std::vector<std::uint8_t> event_bytes_;
    ArcadeInputMap arcade_map_ = ArcadeInputMap::defaults();
    std::string title_;
    std::string config_path_;
    std::optional<log::Settings> logging_;
    std::function<void(float)> custom_menu_;
    bool lobby_available_ = false;
    bool match_mode_ = false;
    bool match_crop_ = false;
    std::vector<PatchItem> patches_;
    unsigned current_slot_ = 1;
    std::array<std::string, 9> slot_labels_;
    std::vector<ArcadeItem> arcade_settings_;
    std::size_t arcade_selection_ = 0;
    std::uint64_t arcade_revision_ = 0;
    VerticalCrop crop_{};
    bool crop_enabled_ = false;
    bool stretch_ = false;
    bool crop_locked_ = false;
    VideoFilter video_filter_ = VideoFilter::Original;
    AudioLevels audio_levels_{};
    AudioMenu audio_menu_ = AudioMenu::Hidden;
    VideoFilterProfile filters_{};
    bool sprite_filters_available_ = false;
    Backend preferred_backend_ = Backend::Automatic;
    Backend active_backend_ = kDefaultBackend;
    bool backend_fallback_ = false;
    bool backend_changed_ = false;
    bool patches_dirty_notice_ = false;
    Page page_ = Page::Main;
    std::optional<Page> last_drawn_page_;
    std::array<MenuNavigation, static_cast<std::size_t>(Page::Choices) + 1> navigation_;
    std::optional<Choices> choices_;
    int player_tab_ = 0;  // 0 = 1P, 1 = 2P
    std::vector<input::DeviceInfo> devices_;
    std::string capture_device_;
    std::uint32_t capture_instance_ = 0;
    int combo_edit_slot_ = 0;  // 0..3 on the combo detail page
    Target capturing_{};
    float current_scale_ = 0.0f;
    bool reset_menu_input_ = false;
};

}  // namespace dream::render::ui
