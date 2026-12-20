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

void ImGuiOverlay::draw_patches_page(Actions& actions, float scale, PatchPage group) {
    const bool cheats = group == PatchPage::Cheats;
    draw_centered_text(i18n::tr(cheats ? "menu.cheats" : "menu.patches"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    for (std::size_t i = 0; i < patches_.size(); ++i) {
        auto& patch = patches_[i];
        if (patch.menu.page != group)
            continue;
        if (patch.menu.separator_before)
            ImGui::Separator();
        char id[32];
        std::snprintf(id, sizeof id, "##patch_%zu", i);
        if (const auto next =
                option_row(id, i18n::tr(patch.menu.label), scale, patch.menu.option, patch.value)) {
            if (patch.menu.live)
                actions.live_patch.emplace(patch.menu.key, *next);
            if (patch.menu.persistent()) {
                patch.value = *next;
                save_config_toml();
                if (!patch.menu.live)
                    patches_dirty_notice_ = true;
            }
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (nav().row("##back3", dream::i18n::tr("ui.back"), scale))
        page_ = parent_page(page_);

    ImGui::Spacing();
    ImGui::Separator();
    const bool show_notice = !cheats && patches_dirty_notice_;
    draw_centered_text(i18n::tr(show_notice ? "patch.saved_notice" : "patch.hint"),
                       show_notice ? kTitleCol : kHintCol);
}

}  // namespace dream::render::ui
