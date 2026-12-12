#include <cstdio>

#include "dream/render/ui/overlay.h"
#include "dream/runtime/i18n.h"

#include "../widgets.h"

namespace dream::render::ui {

namespace {

std::string pretty_key_label(const Binding& b) {
    std::string s = b.label();
    if (s == "`")
        return "~";
    return s;
}

std::string binding_display(const Binding& b, bool is_capturing) {
    if (is_capturing)
        return dream::i18n::tr("ui.press_key");
    if (!b.bound())
        return dream::i18n::tr("ui.unbound");
    return pretty_key_label(b);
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

void ImGuiOverlay::finish_capture(const Binding& captured, bool cancelled) {
    std::lock_guard lock(mutex_);
    if (!cancelled && captured.bound()) {
        const bool is_pad = captured.source != BindSource::Key;
        if (capturing_.kind == TargetKind::Action && capturing_.action >= 0 &&
            capturing_.action < static_cast<int>(kArcadeActionCount)) {
            const auto act = static_cast<ArcadeAction>(capturing_.action);
            arcade_map_.set_device_binding(act, is_pad, captured);
            if (page_ == Page::GameInput)
                device_tab_ = is_pad ? 1 : 0;
            dirty_ = true;
        } else if (capturing_.kind == TargetKind::Combo && capturing_.combo_player >= 0 &&
                   capturing_.combo_player < 2 && capturing_.combo_slot >= 0 &&
                   capturing_.combo_slot < static_cast<int>(kComboSlotCount)) {
            auto& slot = arcade_map_.combos[static_cast<std::size_t>(capturing_.combo_player)]
                                           [static_cast<std::size_t>(capturing_.combo_slot)];
            if (is_pad)
                slot.pad = captured;
            else
                slot.kbd = captured;
            if (page_ == Page::ComboList || page_ == Page::ComboDetail)
                device_tab_ = is_pad ? 1 : 0;
            dirty_ = true;
        }
    }
    if (dirty_)
        save_config_toml();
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
    selected_ = target;
    if (capturing_ == target) {
        capturing_ = {};
        actions.cancel_capture = true;
    } else {
        capturing_ = target;
        actions.request_capture = true;
    }
}

void ImGuiOverlay::draw_system_input_page(Actions& actions, float scale) {
    draw_centered_text(dream::i18n::tr("menu.sys_input"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    const ArcadeAction sys_actions[] = {
        ArcadeAction::SysMenu,    ArcadeAction::SysPause,     ArcadeAction::SysTest,
        ArcadeAction::SysService, ArcadeAction::SysToggleFps, ArcadeAction::SysScreenshot,
    };

    for (ArcadeAction act : sys_actions) {
        const Target tgt{TargetKind::Action, static_cast<int>(act), 0, 0};
        const bool is_cap = (capturing_ == tgt);

        const Binding kbd = arcade_map_.get_device_binding(act, false);
        const Binding pad = arcade_map_.get_device_binding(act, true);
        std::string val;
        if (is_cap) {
            val = dream::i18n::tr("ui.press_key");
        } else if (kbd.bound() && pad.bound()) {
            val = pretty_key_label(kbd) + " / " + pretty_key_label(pad);
        } else if (kbd.bound()) {
            val = pretty_key_label(kbd);
        } else if (pad.bound()) {
            val = pretty_key_label(pad);
        } else {
            val = dream::i18n::tr("ui.unbound");
        }

        char id[32];
        std::snprintf(id, sizeof id, "##sys_row_%u", static_cast<unsigned>(act));
        bool focused = false;
        if (mame_row(id, arcade_action_label(act), scale, val.c_str(), is_cap, &focused))
            begin_or_toggle_capture(tgt, actions);

        if (focused && !is_capturing() &&
            (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
            arcade_map_[act].clear();
            actions.bindings_changed = true;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##sys_reset", dream::i18n::tr("ui.reset_default"), scale)) {
        arcade_map_.reset_system_defaults();
        capturing_ = {};
        actions.cancel_capture = true;
        actions.bindings_changed = true;
    }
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

    bool foc_p = false;
    const bool click_p = mame_row("##game_player", dream::i18n::tr("ui.player"), scale,
                                  player_tab_ == 0 ? "< 1P >" : "< 2P >", true, &foc_p);
    if (click_p ||
        (!is_capturing() && foc_p &&
         (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        player_tab_ = 1 - player_tab_;
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
    }

    bool foc_d = false;
    const bool click_d =
        mame_row("##game_device", dream::i18n::tr("ui.device"), scale,
                 device_tab_ == 0 ? dream::i18n::tr("ui.keyboard") : dream::i18n::tr("ui.gamepad"),
                 true, &foc_d);
    if (click_d ||
        (!is_capturing() && foc_d &&
         (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        device_tab_ = 1 - device_tab_;
        if (is_capturing()) {
            capturing_ = {};
            actions.cancel_capture = true;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const bool is_pad = (device_tab_ == 1);
    const unsigned base =
        static_cast<unsigned>(player_tab_ == 0 ? ArcadeAction::P1Up : ArcadeAction::P2Up);
    constexpr unsigned kOrder[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 10};

    const float list_h = std::min(294.0f * scale, ImGui::GetIO().DisplaySize.y * 0.56f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    if (ImGui::BeginChild("##game_input_list", ImVec2(-1.0f, list_h), false)) {
        for (unsigned offset : kOrder) {
            const auto act = static_cast<ArcadeAction>(base + offset);
            const Target tgt{TargetKind::Action, static_cast<int>(act), 0, 0};
            const bool is_cap = (capturing_ == tgt);
            const Binding b = arcade_map_.get_device_binding(act, is_pad);
            const std::string val = binding_display(b, is_cap);

            char id[32];
            std::snprintf(id, sizeof id, "##game_row_%u", offset);
            bool focused = false;
            if (mame_row(id, arcade_action_label(act), scale, val.c_str(), is_cap, &focused)) {
                begin_or_toggle_capture(tgt, actions);
            }
            if (focused && !is_capturing() &&
                (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
                arcade_map_.clear_device_binding(act, is_pad);
                actions.bindings_changed = true;
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##game_reset", dream::i18n::tr("ui.reset_default"), scale)) {
        arcade_map_.reset_player_defaults(player_tab_, is_pad);
        capturing_ = {};
        actions.cancel_capture = true;
        actions.bindings_changed = true;
    }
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

    bool foc_p = false;
    const bool click_p = mame_row("##combo_player", dream::i18n::tr("ui.player"), scale,
                                  player_tab_ == 0 ? "< 1P >" : "< 2P >", true, &foc_p);
    if (click_p || (foc_p && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                              ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        player_tab_ = 1 - player_tab_;
    }

    bool foc_d = false;
    const bool click_d =
        mame_row("##combo_device", dream::i18n::tr("ui.device"), scale,
                 device_tab_ == 0 ? dream::i18n::tr("ui.keyboard") : dream::i18n::tr("ui.gamepad"),
                 true, &foc_d);
    if (click_d || (foc_d && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                              ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        device_tab_ = 1 - device_tab_;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const bool is_pad = (device_tab_ == 1);
    for (unsigned c = 0; c < kComboSlotCount; ++c) {
        auto& slot = arcade_map_.combos[static_cast<std::size_t>(player_tab_)][c];
        const Binding& cur_b = is_pad ? slot.pad : slot.kbd;
        const std::string mask_str = format_combo_mask(slot.mask);

        std::string summary;
        if (cur_b.bound() && !mask_str.empty())
            summary = pretty_key_label(cur_b) + "  [" + mask_str + "]  >";
        else if (cur_b.bound())
            summary = pretty_key_label(cur_b) + "  [" + dream::i18n::tr("ui.unset") + "]  >";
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
        if (focused &&
            (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
            if (is_pad)
                slot.pad = Binding{};
            else
                slot.kbd = Binding{};
            if (!slot.kbd.bound() && !slot.pad.bound())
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

    const bool is_pad = (device_tab_ == 1);
    auto& slot = arcade_map_.combos[static_cast<std::size_t>(player_tab_)]
                                   [static_cast<std::size_t>(combo_edit_slot_)];
    const Binding& cur_b = is_pad ? slot.pad : slot.kbd;
    const Target tgt{TargetKind::Combo, -1, player_tab_, combo_edit_slot_};
    const bool is_cap = (capturing_ == tgt);

    const std::string key_str = binding_display(cur_b, is_cap);
    bool trig_foc = false;
    if (mame_row("##combo_trig", dream::i18n::tr("combo.trigger_key"), scale, key_str.c_str(),
                 is_cap || cur_b.bound(), &trig_foc)) {
        begin_or_toggle_capture(tgt, actions);
    }
    if (trig_foc && !is_capturing() &&
        (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace))) {
        if (is_pad)
            slot.pad = Binding{};
        else
            slot.kbd = Binding{};
        actions.bindings_changed = true;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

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
