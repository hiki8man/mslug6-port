#include <cstdio>

#include "dream/render/ui/overlay.h"
#include "dream/runtime/i18n.h"

#include "../widgets.h"

namespace dream::render::ui {

void ImGuiOverlay::set_game_menu(std::string title, const std::vector<PatchMenuEntry>& entries) {
    std::lock_guard lock(mutex_);
    title_ = std::move(title);
    patches_dirty_notice_ = false;
    patches_.clear();
    patches_.reserve(entries.size());
    for (const auto& entry : entries) patches_.push_back({entry, entry.option.default_value});
}

void ImGuiOverlay::sync_patch_value(std::string_view key, int value) {
    std::lock_guard lock(mutex_);
    for (auto& item : patches_) {
        if (item.menu.live && item.menu.key == key && item.menu.option.accepts(value)) {
            item.value = value;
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
        if (const auto next =
                option_row(id, i18n::tr(patch.menu.label), scale, patch.menu.option, patch.value)) {
            if (patch.menu.live) {
                // The patch reports its effective value through sync_patch_value.
                actions.live_patch.emplace(patch.menu.key, *next);
            } else {
                patch.value = *next;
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
