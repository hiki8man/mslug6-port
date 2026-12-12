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
        auto& patch = patches_[i];
        const auto row = nav().row(id, dream::i18n::tr(patch.menu.label), scale,
                                   dream::i18n::tr(patch.enabled ? "ui.on" : "ui.off"),
                                   patch.enabled, RowKind::Toggle);
        if (row.delta) {
            const bool enabled = !patch.enabled;
            if (patch.menu.live) {
                actions.live_patch.emplace(patch.menu.key, enabled);
            } else {
                patch.enabled = enabled;
                save_config_toml();
                patches_dirty_notice_ = true;
            }
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (nav().row("##back3", dream::i18n::tr("ui.back"), scale))
        page_ = Page::Main;

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(patches_dirty_notice_ ? dream::i18n::tr("patch.saved_notice")
                                             : dream::i18n::tr("patch.hint"),
                       patches_dirty_notice_ ? kTitleCol : kHintCol);
}

}  // namespace dream::render::ui
