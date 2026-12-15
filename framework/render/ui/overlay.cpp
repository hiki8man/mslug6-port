#include "dream/render/ui/overlay.h"

#include <algorithm>
#include <cstdio>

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
    if (!config_path_.empty())
        load_patches_from_file(config_path_);
}

std::optional<int> ImGuiOverlay::choice_row(const char* id, const char* label, float scale,
                                            const std::vector<std::string>& options, int current,
                                            bool enabled, const char* display) {
    const auto owner = ImGui::GetID(id);
    const int count = static_cast<int>(options.size());
    const bool valid = current >= 0 && current < count;
    std::string value;
    if (!display) {
        value = valid ? "< " + options[current] + " >" : "—";
        display = value.c_str();
    }
    const auto row =
        nav().row(id, label, scale, display, enabled, RowKind::Choice, enabled && count);
    int next = current;
    if (choices_ && choices_->owner == owner && choices_->answer >= 0) {
        // A device can disappear or be remapped while the list is open.
        if (enabled && choices_->labels == options)
            next = choices_->answer;
    } else if (row.delta) {
        next = valid ? (current + row.delta + count) % count : 0;
    } else if (row.activate) {
        choices_ = Choices{owner, label, options, current};
        navigation_[static_cast<std::size_t>(Page::Choices)].select_on_open(valid ? current : 0);
    }
    return next == current ? std::nullopt : std::optional<int>(next);
}

void ImGuiOverlay::draw_choices(float scale) {
    draw_centered_text(choices_->title.c_str(), kTitleCol);
    ImGui::Separator();
    for (std::size_t i = 0; i < choices_->labels.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const bool current = static_cast<int>(i) == choices_->current;
        if (nav().row("##option", choices_->labels[i].c_str(), scale,
                      current ? dream::i18n::tr("ui.current") : nullptr, current))
            choices_->answer = static_cast<int>(i);
        ImGui::PopID();
    }
    ImGui::Separator();
    if (nav().row("##back", dream::i18n::tr("ui.back"), scale))
        choices_.reset();
    draw_centered_text(dream::i18n::tr("ui.choice_hint"), kHintCol);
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
    if (nav().row("##audio", dream::i18n::tr("menu.audio"), scale, ">"))
        page_ = Page::Audio;
    if (!arcade_settings_.empty() &&
        nav().row("##arcade_settings", dream::i18n::tr("menu.arcade_settings"), scale, ">")) {
        page_ = Page::Arcade;
    }
    if (nav().row("##patches", dream::i18n::tr("menu.patches"), scale, ">")) {
        if (!config_path_.empty())
            load_patches_from_file(config_path_);
        page_ = Page::Patches;
    }

    auto& catalog = dream::i18n::global();
    const auto& locales = catalog.locales();
    std::vector<std::string> languages;
    int current = 0;
    for (const auto& locale : locales) {
        if (locale.code == catalog.language())
            current = static_cast<int>(languages.size());
        languages.push_back(locale.name);
    }
    if (const auto next =
            choice_row("##language", dream::i18n::tr("menu.language"), scale, languages, current)) {
        catalog.set_language(locales[*next].code);
        arcade_map_.language = catalog.language();
        actions.bindings_changed = true;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (nav().row("##states", dream::i18n::tr("menu.states"), scale, ">"))
        page_ = Page::States;
    if (nav().row("##resume", dream::i18n::tr("menu.resume"), scale))
        actions.resume = true;
    if (nav().row("##restart", dream::i18n::tr("menu.restart"), scale))
        actions.restart = true;
    if (nav().row("##exit", dream::i18n::tr("menu.exit"), scale))
        actions.quit = true;

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(dream::i18n::tr("menu.main_hint"), kHintCol);
}

void ImGuiOverlay::sync_slots(unsigned current, const std::array<std::string, 9>& labels) {
    std::lock_guard lock(mutex_);
    current_slot_ = current >= 1 && current <= labels.size() ? current : 1;
    slot_labels_ = labels;
}

void ImGuiOverlay::draw_states_page(Actions& actions, float scale) {
    draw_centered_text(dream::i18n::tr("menu.states"), kTitleCol);
    ImGui::Separator();

    const auto value = "< " + std::to_string(current_slot_) + " >";
    const auto row = nav().row("##current", dream::i18n::tr("state.current_slot"), scale,
                               value.c_str(), true, RowKind::Toggle);
    if (row.delta) {
        const int count = static_cast<int>(slot_labels_.size());
        actions.select_slot = (static_cast<int>(current_slot_) - 1 + row.delta + count) % count + 1;
    }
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
                case Page::Arcade:
                    draw_arcade_settings_page(actions, scale);
                    break;
                case Page::Patches:
                    draw_patches_page(actions, scale);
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
