#pragma once

#include <imgui.h>

namespace dream::render::ui {

inline constexpr ImVec4 kTitleCol(1.00f, 0.88f, 0.35f, 1.00f);
inline constexpr ImVec4 kHintCol(0.68f, 0.76f, 0.90f, 0.92f);

void draw_centered_text(const char* text, ImVec4 color);

}  // namespace dream::render::ui
