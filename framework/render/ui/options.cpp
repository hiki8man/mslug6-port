#include <algorithm>

#include "dream/render/ui/overlay.h"
#include "dream/runtime/i18n.h"

#include "widgets.h"

namespace dream::render::ui {

// Return only changes. The owning menu decides how and when to apply or save them.
std::optional<int> ImGuiOverlay::option_row(const char* id, const char* label, float scale,
                                            const MenuOption& option, int current) {
    // A hand-edited volume may be between steps. Keep it adjustable without rounding it.
    if (current < option.first || current > option.last) {
        nav().row(id, label, scale, "—", false, RowKind::Disabled);
        return std::nullopt;
    }
    switch (option.kind) {
        case MenuOption::Kind::Bool:
            return toggle_row(id, label, scale, current != 0, option.default_value != 0);
        case MenuOption::Kind::Choice: {
            std::vector<std::string> labels;
            labels.reserve(option.labels.size());
            for (const auto key : option.labels) labels.emplace_back(i18n::tr(key));
            return choice_row(id, label, scale, labels, current, option.default_value);
        }
        case MenuOption::Kind::Number: {
            auto text = std::to_string(current);
            if (option.format)
                text = i18n::format(option.format, {text});
            text = "< " + text + " >";
            const auto row = nav().row(id, label, scale, text.c_str(), true, RowKind::Number);
            const auto candidate = static_cast<std::int64_t>(current) + row.delta * option.step;
            const auto next = row.clear
                                  ? option.default_value
                                  : std::clamp<std::int64_t>(candidate, option.first, option.last);
            if (next != current)
                return static_cast<int>(next);
            break;
        }
    }
    return std::nullopt;
}

std::optional<bool> ImGuiOverlay::toggle_row(const char* id, const char* label, float scale,
                                             bool current, bool initial) {
    const auto row =
        nav().row(id, label, scale, i18n::tr(current ? "ui.on" : "ui.off"), current, RowKind::Bool);
    if (row.delta || (row.clear && current != initial))
        return !current;
    return std::nullopt;
}

std::optional<int> ImGuiOverlay::choice_row(const char* id, const char* label, float scale,
                                            const std::vector<std::string>& options, int current,
                                            int initial, bool enabled, const char* display) {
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
        if (enabled && choices_->answer < count && choices_->labels == options)
            next = choices_->answer;
    } else if (row.clear && initial >= 0 && initial < count) {
        next = initial;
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

}  // namespace dream::render::ui
