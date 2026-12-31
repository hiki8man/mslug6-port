#include <algorithm>
#include <cmath>
#include <cstdio>

#include "dream/render/ui/overlay.h"

#include <imgui.h>

namespace dream::render::ui {

void ImGuiOverlay::apply_mame_style() {
    ImGui::StyleColorsDark();
    ImVec4* c = ImGui::GetStyle().Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.05f, 0.08f, 0.16f, 0.94f);
    c[ImGuiCol_ChildBg] = ImVec4(0.04f, 0.06f, 0.12f, 0.55f);
    c[ImGuiCol_Border] = ImVec4(0.86f, 0.90f, 0.98f, 0.85f);
    c[ImGuiCol_Separator] = ImVec4(0.75f, 0.82f, 0.95f, 0.45f);
    c[ImGuiCol_Text] = ImVec4(0.92f, 0.95f, 1.00f, 1.00f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.62f, 0.70f, 0.84f, 1.00f);
    c[ImGuiCol_Header] = ImVec4(0.18f, 0.42f, 0.78f, 1.00f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.22f, 0.50f, 0.88f, 0.26f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.22f, 0.50f, 0.88f, 0.40f);
    c[ImGuiCol_Button] = ImVec4(0.15f, 0.22f, 0.36f, 0.90f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.22f, 0.44f, 0.78f, 0.95f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.28f, 0.56f, 0.94f, 1.00f);
    c[ImGuiCol_NavCursor] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.04f, 0.06f, 0.12f, 0.40f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.55f, 0.68f, 0.90f, 0.55f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.68f, 0.80f, 1.00f, 0.80f);
}

void ImGuiOverlay::apply_scaled_style(float scale) {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0.0f;
    s.ChildRounding = 4.0f * scale;
    s.FrameRounding = 3.0f * scale;
    s.PopupRounding = 0.0f;
    s.ScrollbarRounding = 0.0f;
    s.WindowBorderSize = std::max(1.0f, 1.5f * scale);
    s.ChildBorderSize = std::max(1.0f, 1.0f * scale);
    s.FrameBorderSize = std::max(1.0f, 1.0f * scale);
    s.WindowPadding = ImVec2(14.0f * scale, 10.0f * scale);
    s.FramePadding = ImVec2(8.0f * scale, 4.0f * scale);
    s.ItemSpacing = ImVec2(6.0f * scale, 4.0f * scale);
    s.ScrollbarSize = 8.0f * scale;
    current_scale_ = scale;
}

float ImGuiOverlay::update_ui_scale() {
    ImGuiIO& io = ImGui::GetIO();
    const float sx = io.DisplaySize.x / 640.0f;
    const float sy = io.DisplaySize.y / 480.0f;
    const float scale = std::clamp(std::min(sx, sy), 0.90f, 3.0f);
    io.FontGlobalScale = 0.5f * scale;
    if (std::abs(scale - current_scale_) > 0.01f)
        apply_scaled_style(scale);
    return scale;
}

void ImGuiOverlay::draw_fps_corner(float scale, double fps, double speed) {
    const ImGuiIO& io = ImGui::GetIO();
    const int pct_i = static_cast<int>(std::lround(std::max(0.0, speed * 100.0)));
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2f/60fps %d%%", std::max(0.0, fps), pct_i);

    const float margin = 8.0f * scale;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - margin, margin), ImGuiCond_Always,
                            ImVec2(1.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * scale, 4.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.04f, 0.06f, 0.12f, 0.65f));

    constexpr ImGuiWindowFlags kHudFlags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing;

    if (ImGui::Begin("##FpsHud", nullptr, kHudFlags))
        ImGui::TextColored(ImVec4(1.00f, 0.95f, 0.62f, 1.00f), "%s", buf);
    ImGui::End();

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

}  // namespace dream::render::ui
