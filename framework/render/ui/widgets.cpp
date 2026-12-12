#include "widgets.h"

namespace dream::render::ui {

void draw_centered_text(const char* text, ImVec4 color) {
    const float avail = ImGui::GetContentRegionAvail().x;
    const float text_w = ImGui::CalcTextSize(text).x;
    if (text_w < avail)
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - text_w) * 0.5f);
    ImGui::TextColored(color, "%s", text);
}

bool mame_row(const char* id, const char* label, float scale, const char* right_value,
              bool value_highlight, bool* out_focused) {
    const float row_h = 24.0f * scale;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const bool clicked =
        ImGui::Selectable(id, false, ImGuiSelectableFlags_None, ImVec2(width, row_h));
    const bool focused = ImGui::IsItemFocused();
    const bool highlighted = ImGui::IsItemHovered() || focused;
    if (out_focused)
        *out_focused = focused;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (focused)
        dl->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                          ImGui::GetColorU32(ImGuiCol_Header));
    const float pad_x = 10.0f * scale;
    const float text_y = pos.y + (row_h - ImGui::GetTextLineHeight()) * 0.5f;
    const ImU32 left_col =
        highlighted ? IM_COL32(255, 255, 255, 255) : IM_COL32(224, 232, 245, 255);
    dl->AddText(ImVec2(pos.x + pad_x, text_y), left_col, label);

    if (right_value && *right_value) {
        const float vw = ImGui::CalcTextSize(right_value).x;
        const ImU32 val_col = value_highlight ? IM_COL32(255, 230, 96, 255)
                              : highlighted   ? IM_COL32(224, 232, 245, 255)
                                              : IM_COL32(170, 200, 240, 255);
        dl->AddText(ImVec2(pos.x + width - vw - pad_x, text_y), val_col, right_value);
    }
    return clicked;
}

}  // namespace dream::render::ui
