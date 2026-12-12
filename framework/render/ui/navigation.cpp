#include "dream/render/ui/navigation.h"

#include <algorithm>

#include <imgui.h>

namespace dream::render::ui {

void MenuNavigation::select_on_open(std::size_t index) {
    selected_ = 0;
    rows_.clear();
    initial_ = index;
    reveal_ = true;
}

bool MenuNavigation::selected(const char* id) const {
    return selected_ == ImGui::GetID(id);
}

void MenuNavigation::begin(bool blocked, bool changed) {
    blocked_ = blocked;
    pointed_ = 0;
    command_ = Command::None;
    repeating_ = false;
    next_.clear();
    const auto page = std::max<std::size_t>(visible_, 2) - 1;
    visible_ = 0;
    const auto motion = ImGui::GetIO().MouseDelta;
    pointer_moved_ = !changed && (motion.x != 0 || motion.y != 0);
    if (changed || blocked)
        held_key_ = 0;
    if (blocked || ImGui::IsMouseReleased(ImGuiMouseButton_Left))
        return;
    const auto pressed = [](ImGuiKey key) { return ImGui::IsKeyPressed(key, false); };
    // A fresh press always wins over repeat. Only list movement and numeric
    // adjustment are repeatable, with the same timing for both input devices.
    ImGuiKey key = ImGuiKey_None;
    for (auto k : {ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Delete, ImGuiKey_Backspace,
                   ImGuiKey_Home, ImGuiKey_End, ImGuiKey_PageUp, ImGuiKey_PageDown,
                   ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow, ImGuiKey_RightArrow}) {
        if (pressed(k)) {
            key = k;
            break;
        }
    }
    const double now = ImGui::GetTime();
    if (key != ImGuiKey_None) {
        held_key_ = (key == ImGuiKey_UpArrow || key == ImGuiKey_DownArrow ||
                     key == ImGuiKey_LeftArrow || key == ImGuiKey_RightArrow)
                        ? static_cast<int>(key)
                        : 0;
        repeat_at_ = now + 0.32;
    } else if (held_key_) {
        const auto held = static_cast<ImGuiKey>(held_key_);
        if (!ImGui::IsKeyDown(held))
            held_key_ = 0;
        else if (now >= repeat_at_) {
            key = held;
            repeating_ = true;
            repeat_at_ = now + 0.09;
        }
    }
    if (key == ImGuiKey_None)
        return;
    pointer_moved_ = false;
    if (key == ImGuiKey_Enter || key == ImGuiKey_KeypadEnter)
        command_ = Command::Confirm;
    else if (key == ImGuiKey_Delete || key == ImGuiKey_Backspace)
        command_ = Command::Clear;
    else if (key == ImGuiKey_LeftArrow || key == ImGuiKey_RightArrow)
        command_ = key == ImGuiKey_LeftArrow ? Command::Left : Command::Right;
    else if (!rows_.empty()) {
        const auto count = rows_.size();
        auto pos = static_cast<std::size_t>(std::ranges::find(rows_, selected_) - rows_.begin());
        if (key == ImGuiKey_Home)
            pos = 0;
        if (key == ImGuiKey_End)
            pos = count - 1;
        if (key == ImGuiKey_UpArrow)
            pos = pos == 0 ? count - 1 : pos - 1;
        if (key == ImGuiKey_DownArrow)
            pos = (pos + 1) % count;
        if (key == ImGuiKey_PageUp)
            pos = pos > page ? pos - page : 0;
        if (key == ImGuiKey_PageDown)
            pos = std::min(pos + page, count - 1);
        selected_ = rows_[std::min(pos, count - 1)];
        reveal_ = true;
    }
}

RowResult MenuNavigation::row(const char* id, const char* label, float scale, const char* value,
                              bool bright, RowKind kind, bool enabled) {
    const auto uid = ImGui::GetID(id);
    enabled = enabled && kind != RowKind::Disabled;
    if (enabled) {
        if (!selected_ && next_.size() == initial_)
            selected_ = uid;
        next_.push_back(uid);
    }
    const auto pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float height = 24.0f * scale;
    ImGui::BeginDisabled(!enabled || blocked_);
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    ImGui::EndDisabled();
    RowResult result;
    result.selected = enabled && selected_ == uid;
    if (enabled && ImGui::IsItemVisible())
        ++visible_;
    if (enabled && !blocked_) {
        if (clicked || (hovered && pointer_moved_))
            pointed_ = uid;
        const auto cmd = result.selected ? command_ : Command::None;
        result.activate = clicked || cmd == Command::Confirm;
        result.clear = cmd == Command::Clear;
        if (kind == RowKind::Number ||
            (!repeating_ && (kind == RowKind::Choice || kind == RowKind::Toggle))) {
            if (cmd == Command::Left)
                result.delta = -1;
            if (cmd == Command::Right)
                result.delta = 1;
        }
        if (kind == RowKind::Toggle && result.activate)
            result.delta = 1;
        if (kind == RowKind::Number && clicked)
            result.delta = ImGui::GetMousePos().x < pos.x + width * 0.5f ? -1 : 1;
    }

    auto* draw = ImGui::GetWindowDrawList();
    if (result.selected) {
        if (reveal_ &&
            (pos.y < draw->GetClipRectMin().y || pos.y + height > draw->GetClipRectMax().y)) {
            ImGui::SetScrollHereY(pos.y < draw->GetClipRectMin().y ? 0.0f : 1.0f);
        }
        reveal_ = false;
        draw->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + height),
                            ImGui::GetColorU32(ImGuiCol_Header));
    }
    const float pad = 10.0f * scale;
    const float y = pos.y + (height - ImGui::GetTextLineHeight()) * 0.5f;
    const auto dim = IM_COL32(148, 158, 179, 255);
    const auto normal = IM_COL32(224, 232, 245, 255);
    const float right = pos.x + width - pad;
    const float value_x = value && *value ? right - ImGui::CalcTextSize(value).x : right;
    // Long USB product names must not cover the selected-device marker.
    const float edge = value_x < right ? value_x - pad : right;
    draw->PushClipRect(pos, ImVec2(std::max(pos.x, edge), pos.y + height), true);
    draw->AddText(ImVec2(pos.x + pad, y),
                  !enabled          ? dim
                  : result.selected ? IM_COL32_WHITE
                                    : normal,
                  label);
    draw->PopClipRect();
    if (value && *value) {
        const auto color = !enabled          ? dim
                           : bright          ? IM_COL32(255, 230, 96, 255)
                           : result.selected ? normal
                                             : IM_COL32(170, 200, 240, 255);
        draw->AddText(ImVec2(value_x, y), color, value);
    }
    return result;
}

void MenuNavigation::end() {
    // Commit pointer motion after drawing so there can never be two blue rows.
    if (pointed_)
        selected_ = pointed_;
    if (std::ranges::find(next_, selected_) == next_.end()) {
        const auto old =
            static_cast<std::size_t>(std::ranges::find(rows_, selected_) - rows_.begin());
        selected_ = next_.empty() ? 0 : next_[std::min(old, next_.size() - 1)];
        reveal_ = true;
    }
    rows_.swap(next_);
    initial_ = 0;
}

}  // namespace dream::render::ui
