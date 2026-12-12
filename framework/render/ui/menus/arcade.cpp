#include <algorithm>
#include <cstdio>

#include "dream/render/ui/overlay.h"
#include "dream/runtime/i18n.h"

#include "../widgets.h"

namespace dream::render::ui {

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

void ImGuiOverlay::draw_arcade_settings_page(Actions& actions, float scale) {
    using dream::i18n::tr;
    draw_centered_text(tr("menu.arcade_settings"), kTitleCol);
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
        page_ = Page::Main;
    ImGui::Separator();
    const auto& selected = arcade_settings_[arcade_selection_];
    const char* status = selected.pending           ? "arcade.saving"
                         : selected.state.failed    ? "arcade.save_failed"
                         : selected.state.value < 0 ? "arcade.loading"
                                                    : selected.menu.timing;
    draw_centered_text(tr(status), kHintCol);
    draw_centered_text(tr("arcade.hint"), kHintCol);
}

}  // namespace dream::render::ui
