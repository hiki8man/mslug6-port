#include <algorithm>
#include <string>

#include "dream/render/ui/overlay.h"
#include "dream/runtime/i18n.h"

#include "../widgets.h"

namespace dream::render::ui {

AudioLevels ImGuiOverlay::audio_levels() const {
    std::lock_guard lock(mutex_);
    return audio_levels_;
}

void ImGuiOverlay::draw_audio_page(float scale) {
    using dream::i18n::tr;
    draw_centered_text(tr("menu.audio"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    const auto adjust = [&](const char* id, const char* label, int& level) {
        const auto text = "< " + std::to_string(level) + "% >";
        const auto row = nav().row(id, tr(label), scale, text.c_str(), true, RowKind::Number);
        const int next = row.clear ? 100 : std::clamp(level + row.delta * 5, 0, 100);
        if (level != next) {
            level = next;
            save_config_toml();
        }
    };
    adjust("##master", "audio.master", audio_levels_.master);
    adjust("##music", "audio.music", audio_levels_.music);
    adjust("##effects", "audio.effects", audio_levels_.effects);
    adjust("##voice", "audio.voice", audio_levels_.voice);

    ImGui::Spacing();
    ImGui::Separator();
    if (nav().row("##back", tr("ui.back"), scale))
        page_ = Page::Main;
    ImGui::Separator();
    draw_centered_text(tr("audio.hint"), kHintCol);
}

}  // namespace dream::render::ui
