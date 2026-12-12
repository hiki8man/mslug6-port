#include "widgets.h"

namespace dream::render::ui {

void draw_centered_text(const char* text, ImVec4 color) {
    const float avail = ImGui::GetContentRegionAvail().x;
    const float text_w = ImGui::CalcTextSize(text).x;
    if (text_w < avail)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - text_w) * 0.5f);
    ImGui::TextColored(color, "%s", text);
}

}  // namespace dream::render::ui
