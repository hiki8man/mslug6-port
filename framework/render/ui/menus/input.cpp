#include <algorithm>
#include <cstdio>

#include "dream/render/ui/overlay.h"
#include "dream/runtime/i18n.h"

#include "../widgets.h"

namespace dream::render::ui {

namespace {

constexpr int kSystemSlot = 2;

const char* arrow(std::string_view direction) {
    if (direction == "up")
        return "↑";
    if (direction == "down")
        return "↓";
    if (direction == "left")
        return "←";
    if (direction == "right")
        return "→";
    return "";
}

std::string pretty_key_label(const Binding& b, const input::DeviceInfo* device) {
    if (!b.bound())
        return dream::i18n::tr("ui.unbound");
    if (b.source == BindSource::Key)
        return b.code == "`" ? "~" : b.label();
    const std::string_view code = b.code;
    if (code.starts_with("raw_b"))
        return dream::i18n::format("ui.raw_button", {code.substr(5)});
    if (code.starts_with("raw_a"))
        return dream::i18n::format("ui.raw_axis", {code.substr(5)}) + (b.sign < 0 ? " -" : " +");
    if (code.starts_with("raw_h")) {
        const auto sep = code.find('_', 5);
        if (sep != std::string_view::npos)
            return dream::i18n::format("ui.raw_hat", {code.substr(5, sep - 5)}) + " " +
                   arrow(code.substr(sep + 1));
    }
    if (code.starts_with("dp") && *arrow(code.substr(2)))
        return std::string(dream::i18n::tr("ui.dpad")) + " " + arrow(code.substr(2));
    if (code == "leftx" || code == "lefty" || code == "rightx" || code == "righty") {
        const auto* stick =
            dream::i18n::tr(code.front() == 'l' ? "ui.left_stick" : "ui.right_stick");
        return std::string(stick) + " " +
               (code.back() == 'x' ? (b.sign < 0 ? "←" : "→") : (b.sign < 0 ? "↑" : "↓"));
    }
    if (device) {
        const auto it = device->labels.find(b.code);
        if (it != device->labels.end())
            return it->second;
    }
    return b.label();
}

// mame_row draws its value against the right edge. Clip long USB names at a UTF-8 boundary,
// leaving space for both the label and a disconnected device's status.
std::string fit_value(std::string value, const char* label, float scale, const char* suffix = "") {
    const float available = ImGui::GetContentRegionAvail().x - 32.0f * scale -
                            ImGui::CalcTextSize(label).x - ImGui::CalcTextSize(suffix).x;
    if (ImGui::CalcTextSize(value.c_str()).x > available) {
        const char* end = nullptr;
        ImGui::GetFont()->CalcTextSizeA(ImGui::GetFontSize(),
                                        std::max(1.0f, available - ImGui::CalcTextSize("...").x),
                                        0.0f, value.c_str(), nullptr, &end);
        if (end)
            value.resize(static_cast<std::size_t>(end - value.c_str()));
        value += "...";
    }
    return value + suffix;
}

bool clear_pressed() {
    return ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace);
}

std::string format_combo_mask(std::uint8_t mask) {
    std::string out;
    for (unsigned b = 0; b < 6; ++b) {
        if (mask & (1u << b)) {
            if (!out.empty())
                out += '+';
            out += static_cast<char>('1' + b);
        }
    }
    return out;
}

}  // namespace

bool ImGuiOverlay::capture_pending() const {
    std::lock_guard lock(mutex_);
    return is_capturing();
}

void ImGuiOverlay::sync_arcade_input(const ArcadeInputMap& map) {
    std::lock_guard lock(mutex_);
    arcade_map_ = map;
}

void ImGuiOverlay::sync_devices(const std::vector<input::DeviceInfo>& devices) {
    std::lock_guard lock(mutex_);
    devices_ = devices;
}

const input::DeviceInfo* ImGuiOverlay::active_device(int slot) const {
    const auto& key = arcade_map_.selected_device[slot];
    for (const auto& d : devices_)
        if (d.key == key)
            return &d;
    return nullptr;
}

bool ImGuiOverlay::device_available(int slot) const {
    return arcade_map_.selected_device[slot].empty() || active_device(slot) != nullptr;
}

std::string ImGuiOverlay::capture_device() const {
    std::lock_guard lock(mutex_);
    return is_capturing() ? capture_device_ : std::string{};
}

void ImGuiOverlay::finish_capture(const Binding& captured, bool cancelled) {
    std::lock_guard lock(mutex_);
    const int slot = page_ == Page::SystemInput ? kSystemSlot : player_tab_;
    const auto* device = active_device(slot);
    const bool is_pad = !capture_device_.empty();
    // Never commit an event from a reconnected device, even if it reused the saved profile.
    if (!cancelled && is_capturing() && captured.bound() &&
        capture_device_ == arcade_map_.selected_device[slot] &&
        is_pad == (captured.source != BindSource::Key) &&
        (!is_pad || (device && device->instance == capture_instance_))) {
        if (capturing_.kind == TargetKind::Action) {
            arcade_map_.set_device_binding(static_cast<ArcadeAction>(capturing_.action), is_pad,
                                           captured);
        } else {
            auto& combo = arcade_map_.combos[capturing_.combo_player][capturing_.combo_slot];
            (is_pad ? combo.pad : combo.kbd) = captured;
        }
        save_config_toml();
    }
    capturing_ = {};
}

void ImGuiOverlay::draw_input_page(float scale) {
    draw_centered_text(dream::i18n::tr("menu.input"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##sys_input", dream::i18n::tr("menu.sys_input"), scale, ">"))
        page_ = Page::SystemInput;
    if (mame_row("##game_input", dream::i18n::tr("menu.game_input"), scale, ">"))
        page_ = Page::GameInput;
    if (mame_row("##combo_input", dream::i18n::tr("menu.combo_input"), scale, ">"))
        page_ = Page::ComboList;

    ImGui::Spacing();
    ImGui::Separator();
    if (mame_row("##input_back", dream::i18n::tr("ui.back"), scale))
        page_ = parent_page(page_);
}

ArcadeInputMap ImGuiOverlay::take_arcade_input() const {
    std::lock_guard lock(mutex_);
    return arcade_map_;
}

void ImGuiOverlay::begin_or_toggle_capture(const Target& target, Actions& actions) {
    const int slot = page_ == Page::SystemInput ? kSystemSlot : player_tab_;
    if (!device_available(slot))
        return;
    selected_ = target;
    if (capturing_ == target) {
        capturing_ = {};
        actions.cancel_capture = true;
    } else if (!is_capturing()) {
        const auto* device = active_device(slot);
        capture_device_ = arcade_map_.selected_device[slot];
        capture_instance_ = device ? device->instance : 0;
        capturing_ = target;
        actions.request_capture = true;
    }
}

void ImGuiOverlay::draw_device_selector(Actions& actions, float scale, bool system) {
    if (!system) {
        bool focused = false;
        const bool clicked = mame_row("##player", dream::i18n::tr("ui.player"), scale,
                                      player_tab_ == 0 ? "< 1P >" : "< 2P >", true, &focused);
        if (!is_capturing() && (clicked || (focused && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                                                        ImGui::IsKeyPressed(ImGuiKey_RightArrow)))))
            player_tab_ = 1 - player_tab_;
    }
    const int slot = system ? kSystemSlot : player_tab_;
    const auto& key = arcade_map_.selected_device[slot];
    const auto* active = active_device(slot);
    const char* label = dream::i18n::tr("ui.device");
    std::string value = dream::i18n::tr("ui.keyboard");
    if (!key.empty()) {
        const auto& name = active ? active->name : arcade_map_.selected_name[slot];
        const char* status = !active       ? dream::i18n::tr("ui.reconnect")
                             : active->raw ? dream::i18n::tr("ui.raw")
                                           : "";
        // Keep the ordinal visible when two identical controllers have long names.
        auto ordinal = name.rfind(" #");
        if (ordinal != std::string::npos &&
            name.find_first_not_of("0123456789", ordinal + 2) != std::string::npos)
            ordinal = std::string::npos;
        std::string suffix = ordinal == std::string::npos ? "" : name.substr(ordinal);
        suffix += status;
        suffix += " >";
        value = fit_value("< " + name.substr(0, ordinal), label, scale, suffix.c_str());
    }
    bool focused = false;
    const bool clicked = mame_row("##device", label, scale, value.c_str(), true, &focused);
    const bool prev = focused && ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
    const bool next = clicked || (focused && ImGui::IsKeyPressed(ImGuiKey_RightArrow));
    if (!is_capturing() && (prev || next)) {
        // Keyboard is always shareable. Keep a disconnected profile selected until explicitly
        // changed, but skip it and the other player's device when cycling connected inputs.
        std::vector<const input::DeviceInfo*> choices{nullptr};
        int pos = key.empty() ? 0 : -1;
        for (const auto& d : devices_) {
            if (!system && d.key == arcade_map_.selected_device[1 - slot])
                continue;
            if (&d == active)
                pos = static_cast<int>(choices.size());
            choices.push_back(&d);
        }
        const int count = static_cast<int>(choices.size());
        const auto* picked = choices[pos < 0 ? 0 : (pos + (prev ? -1 : 1) + count) % count];
        if ((picked != active || pos < 0) &&
            arcade_map_.select_device(slot, picked ? picked->key : "", picked ? picked->name : "",
                                      picked && picked->raw))
            actions.bindings_changed = true;
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
}

void ImGuiOverlay::draw_binding_row(ArcadeAction act, int slot, Actions& actions, float scale) {
    const Target tgt{TargetKind::Action, static_cast<int>(act), 0, 0};
    const bool is_cap = (capturing_ == tgt);
    const bool pad = !arcade_map_.selected_device[slot].empty();
    const auto* device = active_device(slot);
    std::string value;
    if (is_cap) {
        value = dream::i18n::tr("ui.press_key");
    } else {
        for (const auto& binding : arcade_map_[act]) {
            if (!binding.bound() || (binding.source != BindSource::Key) != pad)
                continue;
            if (!value.empty())
                value += " / ";
            value += pretty_key_label(binding, device);
        }
        if (value.empty())
            value = dream::i18n::tr("ui.unbound");
    }
    const char* label = arcade_action_label(act);
    value = fit_value(std::move(value), label, scale);
    const bool enabled = (!pad || device) && (!is_capturing() || is_cap);
    bool focused = false;
    ImGui::BeginDisabled(!enabled);
    const std::string id = std::string("##") + arcade_action_key(act);
    if (mame_row(id.c_str(), label, scale, value.c_str(), is_cap, &focused))
        begin_or_toggle_capture(tgt, actions);
    if (enabled && focused && !is_capturing() && clear_pressed()) {
        arcade_map_.clear_device_binding(act, pad);
        actions.bindings_changed = true;
    }
    ImGui::EndDisabled();
}

void ImGuiOverlay::draw_system_input_page(Actions& actions, float scale) {
    draw_centered_text(dream::i18n::tr("menu.sys_input"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    draw_device_selector(actions, scale, true);

    const ArcadeAction sys_actions[] = {
        ArcadeAction::SysMenu,    ArcadeAction::SysPause,     ArcadeAction::SysTest,
        ArcadeAction::SysService, ArcadeAction::SysToggleFps, ArcadeAction::SysScreenshot,
    };
    for (ArcadeAction act : sys_actions) draw_binding_row(act, kSystemSlot, actions, scale);

    const bool is_pad = !arcade_map_.selected_device[kSystemSlot].empty();
    if (!is_pad) {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::BeginDisabled();
        mame_row("##fullscreen", dream::i18n::tr("ui.fullscreen"), scale, "F11 / Alt + Enter");
        mame_row("##capture", dream::i18n::tr("ui.frame_capture"), scale, "Ctrl + F11");
        ImGui::EndDisabled();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::BeginDisabled(is_capturing() || !device_available(kSystemSlot));
    if (mame_row("##sys_reset", dream::i18n::tr("ui.reset_default"), scale)) {
        arcade_map_.reset_system_defaults(is_pad);
        actions.bindings_changed = true;
    }
    ImGui::EndDisabled();
    if (mame_row("##sys_back", dream::i18n::tr("ui.back"), scale)) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        selected_ = {};
        page_ = parent_page(page_);
    }

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(
        is_capturing() ? dream::i18n::tr("ui.capture_hint") : dream::i18n::tr("ui.input_hint"),
        is_capturing() ? kTitleCol : kHintCol);
}

void ImGuiOverlay::draw_game_input_page(Actions& actions, float scale) {
    draw_centered_text(dream::i18n::tr("menu.game_input"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    draw_device_selector(actions, scale, false);
    const bool is_pad = !arcade_map_.selected_device[player_tab_].empty();
    const unsigned base =
        static_cast<unsigned>(player_tab_ == 0 ? ArcadeAction::P1Up : ArcadeAction::P2Up);
    constexpr unsigned kOrder[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 10};

    // Leave room for both selectors, reset, back and the hint. Only the
    // bindings list should scroll at the native 640x480 window size.
    const float list_h = std::clamp(ImGui::GetIO().DisplaySize.y * 0.96f - 212.0f * scale,
                                    112.0f * scale, 294.0f * scale);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    if (ImGui::BeginChild("##game_input_list", ImVec2(-1.0f, list_h),
                          ImGuiChildFlags_NavFlattened)) {
        for (unsigned offset : kOrder)
            draw_binding_row(static_cast<ArcadeAction>(base + offset), player_tab_, actions, scale);
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::BeginDisabled(is_capturing() || !device_available(player_tab_));
    if (mame_row("##game_reset", dream::i18n::tr("ui.reset_default"), scale)) {
        arcade_map_.reset_player_defaults(player_tab_, is_pad);
        actions.bindings_changed = true;
    }
    ImGui::EndDisabled();
    if (mame_row("##game_back", dream::i18n::tr("ui.back"), scale)) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        selected_ = {};
        page_ = parent_page(page_);
    }

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(
        is_capturing() ? dream::i18n::tr("ui.capture_hint") : dream::i18n::tr("ui.input_hint"),
        is_capturing() ? kTitleCol : kHintCol);
}

void ImGuiOverlay::draw_combo_list_page(Actions& actions, float scale) {
    draw_centered_text(dream::i18n::tr("menu.combo_input"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    draw_device_selector(actions, scale, false);
    const bool is_pad = !arcade_map_.selected_device[player_tab_].empty();
    const auto* device = active_device(player_tab_);
    const bool available = !is_pad || device;
    ImGui::BeginDisabled(!available);
    for (unsigned c = 0; c < kComboSlotCount; ++c) {
        auto& slot = arcade_map_.combos[static_cast<std::size_t>(player_tab_)][c];
        const Binding& cur_b = is_pad ? slot.pad : slot.kbd;
        const std::string mask_str = format_combo_mask(slot.mask);

        std::string summary;
        if (cur_b.bound() && !mask_str.empty())
            summary = pretty_key_label(cur_b, device) + "  [" + mask_str + "]  >";
        else if (cur_b.bound())
            summary =
                pretty_key_label(cur_b, device) + "  [" + dream::i18n::tr("ui.unset") + "]  >";
        else if (!mask_str.empty())
            summary = std::string(dream::i18n::tr("ui.unbound")) + "  [" + mask_str + "]  >";
        else
            summary = std::string(dream::i18n::tr("ui.unbound")) + "  >";

        char id[24];
        std::snprintf(id, sizeof id, "##combo_slot_%u", c);
        const std::string label = dream::i18n::format("combo.slot", {std::to_string(c + 1)});
        bool focused = false;
        if (mame_row(id, label.c_str(), scale, summary.c_str(), cur_b.bound() && !mask_str.empty(),
                     &focused)) {
            combo_edit_slot_ = static_cast<int>(c);
            selected_ = {};
            page_ = Page::ComboDetail;
        }
        if (available && focused && clear_pressed()) {
            (is_pad ? slot.pad : slot.kbd) = {};
            slot.mask = 0;
            actions.bindings_changed = true;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##combo_reset", dream::i18n::tr("ui.reset_default"), scale)) {
        arcade_map_.reset_combo_defaults(player_tab_, is_pad);
        actions.bindings_changed = true;
    }
    ImGui::EndDisabled();
    if (mame_row("##combo_back", dream::i18n::tr("ui.back"), scale)) {
        page_ = parent_page(page_);
    }

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(dream::i18n::tr("combo.list_hint"), kHintCol);
}

void ImGuiOverlay::draw_combo_detail_page(Actions& actions, float scale) {
    const std::string title =
        dream::i18n::format("combo.detail_title",
                            {player_tab_ == 0 ? "1P" : "2P", std::to_string(combo_edit_slot_ + 1)});
    draw_centered_text(title.c_str(), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    const bool is_pad = !arcade_map_.selected_device[player_tab_].empty();
    const auto* device = active_device(player_tab_);
    if (is_pad && !device) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        page_ = Page::ComboList;
        return;
    }
    auto& slot = arcade_map_.combos[static_cast<std::size_t>(player_tab_)]
                                   [static_cast<std::size_t>(combo_edit_slot_)];
    const Binding& cur_b = is_pad ? slot.pad : slot.kbd;
    const Target tgt{TargetKind::Combo, -1, player_tab_, combo_edit_slot_};
    const bool is_cap = (capturing_ == tgt);

    const std::string key_str =
        is_cap ? dream::i18n::tr("ui.press_key") : pretty_key_label(cur_b, device);
    bool trig_foc = false;
    if (mame_row("##combo_trig", dream::i18n::tr("combo.trigger_key"), scale, key_str.c_str(),
                 is_cap || cur_b.bound(), &trig_foc)) {
        begin_or_toggle_capture(tgt, actions);
    }
    if (trig_foc && !is_capturing() && clear_pressed()) {
        if (is_pad)
            slot.pad = Binding{};
        else
            slot.kbd = Binding{};
        actions.bindings_changed = true;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::BeginDisabled(is_capturing());
    for (unsigned b = 0; b < 6; ++b) {
        const bool on = (slot.mask & (1u << b)) != 0;
        char id[24];
        std::snprintf(id, sizeof id, "##combo_btn_%u", b);
        const std::string label = dream::i18n::format("combo.button", {std::to_string(b + 1)});
        bool foc = false;
        const bool clicked =
            mame_row(id, label.c_str(), scale,
                     on ? dream::i18n::tr("ui.on") : dream::i18n::tr("ui.off"), on, &foc);
        if (clicked || (!is_capturing() && foc &&
                        (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                         ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
            slot.mask ^= static_cast<std::uint8_t>(1u << b);
            actions.bindings_changed = true;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##combo_clear_this", dream::i18n::tr("combo.clear"), scale)) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        if (is_pad)
            slot.pad = Binding{};
        else
            slot.kbd = Binding{};
        slot.mask = 0;
        actions.bindings_changed = true;
    }
    ImGui::EndDisabled();
    if (mame_row("##combo_detail_back", dream::i18n::tr("ui.back"), scale)) {
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
        selected_ = {};
        page_ = Page::ComboList;
    }

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(
        is_capturing() ? dream::i18n::tr("ui.capture_hint") : dream::i18n::tr("combo.detail_hint"),
        is_capturing() ? kTitleCol : kHintCol);
}

}  // namespace dream::render::ui
