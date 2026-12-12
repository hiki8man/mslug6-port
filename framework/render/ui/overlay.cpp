#include "dream/render/ui/overlay.h"

#include <algorithm>

#include "dream/runtime/i18n.h"

#include "widgets.h"

namespace dream::render::ui {

ImGuiOverlay::Page ImGuiOverlay::parent_page(Page page) {
    switch (page) {
        case Page::SystemInput:
        case Page::GameInput:
        case Page::ComboList:
            return Page::Input;
        case Page::ComboDetail:
            return Page::ComboList;
        default:
            return Page::Main;
    }
}

bool ImGuiOverlay::handle_back() {
    std::lock_guard lock(mutex_);
    if (page_ == Page::Main)
        return false;
    page_ = parent_page(page_);
    selected_ = {};
    capturing_ = {};
    return true;
}

void ImGuiOverlay::reset_to_root() {
    std::lock_guard lock(mutex_);
    page_ = Page::Main;
    last_drawn_page_.reset();
    event_bytes_.clear();
    reset_menu_input_ = true;
    selected_ = {};
    capturing_ = {};
    patches_dirty_notice_ = false;
    if (!config_path_.empty())
        load_patches_from_file(config_path_);
}

void ImGuiOverlay::draw_main_page(Actions& actions, float scale) {
    draw_centered_text(title_.c_str(), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##input", dream::i18n::tr("menu.input"), scale, ">")) {
        selected_ = {};
        page_ = Page::Input;
    }
    if (mame_row("##video", dream::i18n::tr("menu.video"), scale, ">"))
        page_ = Page::Video;
    if (!arcade_settings_.empty() &&
        mame_row("##arcade_settings", dream::i18n::tr("menu.arcade_settings"), scale, ">")) {
        selected_ = {};
        page_ = Page::Arcade;
    }
    if (mame_row("##patches", dream::i18n::tr("menu.patches"), scale, ">")) {
        if (!config_path_.empty())
            load_patches_from_file(config_path_);
        page_ = Page::Patches;
    }

    const std::string lang_val = "< " + std::string(dream::i18n::global().language_name()) + " >";
    bool foc_lang = false;
    const bool click_lang = mame_row("##language", dream::i18n::tr("menu.language"), scale,
                                     lang_val.c_str(), false, &foc_lang);
    const bool prev_lang = foc_lang && ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
    const bool next_lang = click_lang || (foc_lang && ImGui::IsKeyPressed(ImGuiKey_RightArrow));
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
}

void ImGuiOverlay::draw_contents(const OverlayState& state, Actions& actions) {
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
        if (page_ == Page::Arcade || page_ == Page::GameInput || page_ == Page::SystemInput ||
            page_ == Page::ComboList || page_ == Page::ComboDetail)
            ImGui::SetNextWindowSizeConstraints(ImVec2(panel_w, 0.0f),
                                                ImVec2(panel_w, io.DisplaySize.y * 0.96f));

        constexpr ImGuiWindowFlags kFlags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize;

        if (ImGui::Begin("##MameMenu", nullptr, kFlags)) {
            if (last_drawn_page_ != page_) {
                last_drawn_page_ = page_;
                ImGui::SetKeyboardFocusHere();
            }
            switch (page_) {
                case Page::Main:
                    draw_main_page(actions, scale);
                    break;
                case Page::Input:
                    draw_input_page(scale);
                    break;
                case Page::SystemInput:
                    draw_system_input_page(actions, scale);
                    break;
                case Page::GameInput:
                    draw_game_input_page(actions, scale);
                    break;
                case Page::ComboList:
                    draw_combo_list_page(actions, scale);
                    break;
                case Page::ComboDetail:
                    draw_combo_detail_page(actions, scale);
                    break;
                case Page::Video:
                    draw_video_page(actions, scale);
                    break;
                case Page::Arcade:
                    draw_arcade_settings_page(actions, scale);
                    break;
                case Page::Patches:
                    draw_patches_page(actions, scale);
                    break;
            }
            if (actions.bindings_changed)
                save_config_toml();
        }
        ImGui::End();
    }

    ImGui::Render();
}

}  // namespace dream::render::ui
