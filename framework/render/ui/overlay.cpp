#include "dream/render/ui/overlay.h"

#include <algorithm>
#include <cstdio>

#include "dream/runtime/i18n.h"

#include "widgets.h"

namespace dream::render::ui {

void ImGuiOverlay::set_lobby_available(bool available) {
    std::lock_guard lock(mutex_);
    lobby_available_ = available;
}

void ImGuiOverlay::set_custom_menu(std::function<void(float)> draw) {
    std::lock_guard lock(mutex_);
    custom_menu_ = std::move(draw);
}

void ImGuiOverlay::set_match_mode(bool crop_enabled) {
    std::lock_guard lock(mutex_);
    match_mode_ = true;
    custom_menu_ = {};
    match_crop_ = crop_enabled;
    crop_enabled_ = match_crop_;
    crop_locked_ = false;
    page_ = Page::Main;
    player_tab_ = 0;
    choices_.reset();
    last_drawn_page_.reset();
}

ImGuiOverlay::Page ImGuiOverlay::parent_page(Page page) {
    switch (page) {
        case Page::SystemInput:
        case Page::GameInput:
        case Page::ComboList:
            return Page::Input;
        case Page::ComboDetail:
            return Page::ComboList;
        case Page::Arcade:
        case Page::Patches:
        case Page::Cheats:
            return Page::More;
        default:
            return Page::Main;
    }
}

void ImGuiOverlay::reset_input() {
    event_bytes_.clear();
    reset_menu_input_ = true;
}

bool ImGuiOverlay::handle_back() {
    std::lock_guard lock(mutex_);
    reset_input();
    if (choices_) {
        choices_.reset();
        return true;
    }
    if (page_ == Page::Main)
        return false;
    page_ = parent_page(page_);
    return true;
}

void ImGuiOverlay::reopen_menu() {
    std::lock_guard lock(mutex_);
    // Tab hides the current page. Returning with Esc is a separate operation.
    reset_input();
    last_drawn_page_.reset();
    if (!match_mode_ && !config_path_.empty())
        load_patches_from_file(config_path_);
}

void ImGuiOverlay::draw_main_page(Actions& actions, float scale) {
    draw_centered_text(title_.c_str(), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    if (nav().row("##input", dream::i18n::tr("menu.input"), scale, ">")) {
        page_ = Page::Input;
    }
    if (nav().row("##video", dream::i18n::tr("menu.video"), scale, ">"))
        page_ = Page::Video;
    if (audio_menu_ != AudioMenu::Hidden &&
        nav().row("##audio", dream::i18n::tr("menu.audio"), scale, ">"))
        page_ = Page::Audio;
    if (match_mode_)
        draw_language_row(actions, scale);
    else if (nav().row("##more", i18n::tr("menu.more"), scale, ">"))
        page_ = Page::More;

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (match_mode_) {
        if (nav().row("##resume", i18n::tr("menu.resume_match"), scale))
            actions.resume = true;
    } else {
        if (lobby_available_ && nav().row("##lan", i18n::tr("menu.lan"), scale, ">"))
            actions.open_lobby = true;
        if (nav().row("##states", i18n::tr("menu.states"), scale, ">"))
            page_ = Page::States;

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        if (nav().row("##restart", i18n::tr("menu.restart"), scale))
            actions.restart = true;
    }
    if (nav().row("##exit", i18n::tr(match_mode_ ? "menu.leave_match" : "menu.exit"), scale))
        actions.quit = true;

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(i18n::tr("menu.main_hint"), kHintCol);
}

void ImGuiOverlay::draw_more_page(Actions& actions, float scale) {
    draw_centered_text(i18n::tr("menu.more"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    if (!arcade_settings_.empty() &&
        nav().row("##arcade_settings", i18n::tr("menu.arcade_settings"), scale, ">"))
        page_ = Page::Arcade;
    const auto has_page = [&](PatchPage page) {
        return std::ranges::any_of(patches_,
                                   [page](const auto& item) { return item.menu.page == page; });
    };
    if (has_page(PatchPage::Patches) &&
        nav().row("##patches", i18n::tr("menu.patches"), scale, ">")) {
        if (!config_path_.empty())
            load_patches_from_file(config_path_);
        page_ = Page::Patches;
    }
    if (has_page(PatchPage::Cheats) && nav().row("##cheats", i18n::tr("menu.cheats"), scale, ">"))
        page_ = Page::Cheats;

    ImGui::Separator();
    draw_language_row(actions, scale);
    ImGui::Separator();
    if (nav().row("##back", i18n::tr("ui.back"), scale))
        page_ = parent_page(page_);
}

void ImGuiOverlay::draw_language_row(Actions& actions, float scale) {
    auto& catalog = dream::i18n::global();
    const auto& locales = catalog.locales();
    std::vector<std::string> languages;
    int current = 0;
    int initial = 0;
    for (const auto& locale : locales) {
        if (locale.code == "en")
            initial = static_cast<int>(languages.size());
        if (locale.code == catalog.language())
            current = static_cast<int>(languages.size());
        languages.push_back(locale.name);
    }
    if (const auto next = choice_row("##language", dream::i18n::tr("menu.language"), scale,
                                     languages, current, initial)) {
        catalog.set_language(locales[*next].code);
        arcade_map_.language = catalog.language();
        actions.bindings_changed = true;
    }
}

void ImGuiOverlay::sync_slots(unsigned current, const std::array<std::string, 9>& labels) {
    std::lock_guard lock(mutex_);
    current_slot_ = current >= 1 && current <= labels.size() ? current : 1;
    slot_labels_ = labels;
}

void ImGuiOverlay::draw_states_page(Actions& actions, float scale) {
    draw_centered_text(dream::i18n::tr("menu.states"), kTitleCol);
    ImGui::Separator();

    std::vector<std::string> slots;
    for (unsigned i = 1; i <= slot_labels_.size(); ++i) slots.push_back(std::to_string(i));
    if (const auto next = choice_row("##current", i18n::tr("state.current_slot"), scale, slots,
                                     static_cast<int>(current_slot_) - 1))
        actions.select_slot = static_cast<unsigned>(*next + 1);
    if (nav().row("##save", dream::i18n::tr("state.save"), scale, "F7"))
        actions.save_slot = true;
    if (nav().row("##load", dream::i18n::tr("state.load"), scale, "F8"))
        actions.load_slot = true;
    if (actions.save_slot || actions.load_slot)
        actions.select_slot = current_slot_;

    ImGui::Separator();
    for (unsigned i = 0; i < slot_labels_.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const bool current = current_slot_ == i + 1;
        auto label = dream::i18n::format("state.slot_name", {std::to_string(i + 1)});
        if (current)
            label += std::string("  (") + dream::i18n::tr("ui.current") + ")";
        if (nav().row("##slot", label.c_str(), scale, slot_labels_[i].c_str(), current) && !current)
            actions.select_slot = i + 1;
        ImGui::PopID();
    }
    if (actions.select_slot)
        current_slot_ = actions.select_slot;

    ImGui::Separator();
    if (nav().row("##back", dream::i18n::tr("ui.back"), scale))
        page_ = Page::Main;
    ImGui::Separator();
    draw_centered_text(dream::i18n::tr("state.hint"), kHintCol);
}

void ImGuiOverlay::draw_contents(const OverlayState& state, Actions& actions) {
    const float scale = update_ui_scale();
    const ImGuiIO& io = ImGui::GetIO();

    ImGui::NewFrame();

    if (state.show_menu && custom_menu_) {
        custom_menu_(scale);
        ImGui::Render();
        return;
    }

    if (state.dim_background) {
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0.0f, 0.0f), io.DisplaySize,
                                                      IM_COL32(0, 0, 0, 128));
    }

    if (state.show_fps)
        draw_fps_corner(scale, state.fps, state.speed);

    if (state.notice_key && !state.show_menu) {
        const auto text =
            state.notice_slot
                ? dream::i18n::format(state.notice_key, {std::to_string(state.notice_slot)})
                : dream::i18n::tr(state.notice_key);
        const auto* message = text.c_str();
        const auto size = ImGui::CalcTextSize(message);
        const float x = (io.DisplaySize.x - size.x) * 0.5f;
        const float y = io.DisplaySize.y * 0.87f - size.y * 0.5f;
        auto* draw = ImGui::GetForegroundDrawList();
        draw->AddRectFilled(ImVec2(x - 10 * scale, y - 5 * scale),
                            ImVec2(x + size.x + 10 * scale, y + size.y + 5 * scale),
                            IM_COL32(13, 21, 38, 230), 3 * scale);
        draw->AddText(ImVec2(x, y), IM_COL32_WHITE, message);
    }

    if (state.show_menu) {
        std::lock_guard lock(mutex_);
        const float panel_w = std::min(400.0f * scale, io.DisplaySize.x * 0.94f);
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                                ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(panel_w, 0.0f), ImGuiCond_Always);
        ImGui::SetNextWindowSizeConstraints(ImVec2(panel_w, 0.0f),
                                            ImVec2(panel_w, io.DisplaySize.y * 0.96f));
        const bool answering = choices_ && choices_->answer >= 0;
        const Page drawing = choices_ && !answering ? Page::Choices : page_;
        const bool changed = last_drawn_page_ != drawing;
        // Separate windows let ImGui preserve the scroll offset of each page.
        char name[36];
        std::snprintf(name, sizeof name, "##ArcadeMenu%u", static_cast<unsigned>(drawing));
        constexpr ImGuiWindowFlags kFlags =
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoNav;
        if (ImGui::Begin(name, nullptr, kFlags)) {
            last_drawn_page_ = drawing;
            nav().begin(is_capturing() || answering || reset_menu_input_, changed);
            switch (drawing) {
                case Page::Choices:
                    draw_choices(scale);
                    break;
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
                case Page::Audio:
                    draw_audio_page(scale);
                    break;
                case Page::More:
                    draw_more_page(actions, scale);
                    break;
                case Page::Arcade:
                    draw_arcade_settings_page(actions, scale);
                    break;
                case Page::Patches:
                    draw_patches_page(actions, scale, PatchPage::Patches);
                    break;
                case Page::Cheats:
                    draw_patches_page(actions, scale, PatchPage::Cheats);
                    break;
                case Page::States:
                    draw_states_page(actions, scale);
                    break;
            }
            nav().end();
            if (answering)
                choices_.reset();
            if (actions.bindings_changed)
                save_config_toml();
        }
        ImGui::End();
    }

    ImGui::Render();
}

}  // namespace dream::render::ui
