#include <cstdio>

#include "dream/render/ui/overlay.h"
#include "dream/runtime/i18n.h"

#include "../widgets.h"

namespace dream::render::ui {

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

void ImGuiOverlay::draw_patches_page(Actions& actions, float scale) {
    draw_centered_text(dream::i18n::tr("menu.patches"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    for (std::size_t i = 0; i < patches_.size(); ++i) {
        char id[32];
        std::snprintf(id, sizeof id, "##patch_%zu", i);
        bool foc = false;
        const bool clicked =
            mame_row(id, dream::i18n::tr(patches_[i].menu.label), scale,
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
        page_ = Page::Main;

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(patches_dirty_notice_ ? dream::i18n::tr("patch.saved_notice")
                                             : dream::i18n::tr("patch.hint"),
                       patches_dirty_notice_ ? kTitleCol : kHintCol);
}

}  // namespace dream::render::ui
