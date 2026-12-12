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
        ImGui::PushID(static_cast<int>(i));
        const bool selected = nav().selected("##arcade");
        const bool is_switch = menu.choices.size() == 2 &&
                               std::string_view(menu.choices.front()) == "arcade.off" &&
                               std::string_view(menu.choices.back()) == "arcade.on";
        int next = value;
        if (!ready) {
            nav().row("##arcade", tr(menu.label), row_scale, "—", false, RowKind::Disabled);
        } else if (!menu.choices.empty() && !is_switch) {
            std::vector<std::string> values;
            for (const char* key : menu.choices) values.emplace_back(tr(key));
            const int index = (value - menu.first) / menu.step;
            const std::string display =
                selected ? "< " + values[index] + " >" : values[index] + "   ";
            if (const auto picked = choice_row("##arcade", tr(menu.label), row_scale, values, index,
                                               true, display.c_str()))
                next = menu.first + *picked * menu.step;
        } else {
            std::string display;
            if (is_switch)
                display = tr(menu.choices[(value - menu.first) / menu.step]);
            else if (menu.format)
                display = dream::i18n::format(menu.format, {std::to_string(value)});
            else
                display = std::to_string(value);
            display = selected ? "< " + display + " >" : display + "   ";
            const auto row = nav().row("##arcade", tr(menu.label), row_scale, display.c_str(),
                                       false, is_switch ? RowKind::Toggle : RowKind::Number);
            if (row.delta)
                next = is_switch ? (value == menu.first ? menu.last : menu.first)
                                 : std::clamp(value + row.delta * menu.step, menu.first, menu.last);
        }
        if (nav().selected("##arcade"))
            arcade_selection_ = i;
        ImGui::PopID();
        if (next == value || actions.arcade_setting)
            continue;
        const ArcadeSettingChange change{i, next, ++arcade_revision_};
        arcade_selection_ = i;
        item.pending = change;
        actions.arcade_setting = change;
    }
    ImGui::Separator();
    if (nav().row("##arcade_back", tr("ui.back"), row_scale))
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
