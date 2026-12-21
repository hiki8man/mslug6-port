#include "netplay/lobby_view.h"

#include <algorithm>

#include "dream/runtime/i18n.h"

#include "render/ui/widgets.h"

namespace dream::netplay {
namespace {

using render::ui::draw_centered_text;
using render::ui::kHintCol;
using render::ui::kTitleCol;
using render::ui::MenuNavigation;
using render::ui::RowKind;

const char* label(const char* en, const char* cn, const char* tw) {
    const auto& lang = i18n::global().language();
    return lang == "zh_CN" ? cn : lang == "zh_TW" ? tw : en;
}

void heading(const char* title) {
    draw_centered_text(title, kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();
}

void hint(const char* text) {
    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(text, kHintCol);
}

bool number(MenuNavigation& nav, float scale, const char* id, const char* name, unsigned& value,
            unsigned low, unsigned high, unsigned reset) {
    const std::string shown = "< " + std::to_string(value) + " >";
    const auto edit = nav.row(id, name, scale, shown.c_str(), true, RowKind::Number);
    const unsigned old = value;
    if (edit.clear)
        value = std::clamp(reset, low, high);
    else if (edit.delta < 0 && value > low)
        --value;
    else if (edit.delta > 0 && value < high)
        ++value;
    return value != old;
}

// The controller validates the address and port when connecting. Keep typing,
// selection and clipboard shortcuts in ImGui's normal single-line editor.
int address_filter(ImGuiInputTextCallbackData* data) {
    const auto c = data->EventChar;
    return (c >= '0' && c <= '9') || c == '.' || c == ':' ? 0 : 1;
}

}  // namespace

void LobbyView::draw_home(float scale) {
    heading(i18n::tr("menu.lan"));
    if (nav_.row("##create", label("Create Room", "创建房间", "建立房間"), scale, ">"))
        action = LobbyAction::Create;
    if (nav_.row("##join", label("Join Room", "加入房间", "加入房間"), scale, ">"))
        action = LobbyAction::Join;
    ImGui::Separator();
    const auto* back = paused_game ? "menu.resume" : embedded ? "menu.return_offline" : "menu.exit";
    if (nav_.row("##quit", i18n::tr(back), scale))
        action = LobbyAction::Quit;
    hint(label("↑/↓ Select   Enter Confirm", "↑/↓ 选择   Enter 确认", "↑/↓ 選擇   Enter 確認"));
}

void LobbyView::draw_join(float scale, bool opening) {
    heading(label("Join Room", "加入房间", "加入房間"));
    ImGui::TextUnformatted(label("Host IPv4 address (port optional)", "房主 IPv4 地址（端口可选）",
                                 "房主 IPv4 位址（連接埠可選）"));
    char text[64]{};
    std::copy_n(address.data(), std::min(address.size(), sizeof text - 1), text);
    if (opening)
        ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint(
        "##address", "IPv4[:10086]", text, sizeof text,
        ImGuiInputTextFlags_CallbackCharFilter | ImGuiInputTextFlags_AutoSelectAll, address_filter);
    address = text;
    ImGui::Spacing();
    // Only the menu handles a fresh Enter. Holding the key that opened this
    // page must not submit the editor's initial value on auto-repeat.
    if (nav_.row("##connect", label("Connect", "连接", "連線"), scale))
        action = LobbyAction::Connect;
    if (nav_.row("##back", i18n::tr("ui.back"), scale))
        action = LobbyAction::Back;
    hint(label("Ctrl+V Paste   Enter Connect   Esc Back", "Ctrl+V 粘贴   Enter 连接   Esc 返回",
               "Ctrl+V 貼上   Enter 連線   Esc 返回"));
}

void LobbyView::draw_room(float scale) {
    heading(i18n::tr("menu.lan"));
    const float info_scale = scale * 0.86f;
    nav_.row("##port", label("Host port", "房主端口", "房主連接埠"), info_scale,
             std::to_string(room.port).c_str(), false, RowKind::Disabled);
    const auto rtt = room.rtt_ms ? std::to_string(*room.rtt_ms) + " ms" : "-- ms";
    nav_.row("##rtt", label("Round trip (RTT)", "往返延迟 (RTT)", "往返延遲 (RTT)"), info_scale,
             rtt.c_str(), false, RowKind::Disabled);

    const auto player = [&](unsigned seat, const char* id, const char* name) {
        const bool local = host == (seat == 0);
        const bool ready = local ? room.local_ready : room.peer_ready;
        const auto who =
            std::string(name) + (local ? label("  (You)", "  (本机)", "  (本機)") : "");
        const auto* status = !local && !room.connected
                                 ? label("Waiting for player", "等待连接", "等待連線")
                             : ready ? label("Ready", "已准备", "已準備")
                                     : label("Not ready", "未准备", "未準備");
        nav_.row(id, who.c_str(), info_scale, status, false, RowKind::Disabled);
    };
    player(0, "##host", label("1P  Host", "1P  房主", "1P  房主"));
    player(1, "##guest", label("2P  Guest", "2P  客机", "2P  客機"));
    ImGui::Separator();

    const auto* input_delay = label("Input Delay (D)", "输入延迟 (D)", "輸入延遲 (D)");
    const auto* ahead = label("Run-Ahead (RA)", "延时抵消 (RA)", "延時抵消 (RA)");
    const bool editing = host && !room.local_ready;
    if (editing) {
        if (number(nav_, scale, "##delay", input_delay, delay, 0, 8, 2)) {
            runahead = std::min(runahead, delay);
            action = LobbyAction::Rules;
        }
        if (number(nav_, scale, "##ra", ahead, runahead, 0, std::min(3u, delay), 1))
            action = LobbyAction::Rules;
    } else {
        nav_.row("##delay", input_delay, scale, std::to_string(room.delay).c_str(), false,
                 RowKind::Disabled);
        nav_.row("##ra", ahead, scale, std::to_string(room.ra).c_str(), false, RowKind::Disabled);
    }
    for (std::size_t i = 0; i < definitions.size(); ++i) {
        const auto& [key, name, option] = definitions[i];
        const auto* title = i18n::tr(name);
        auto& value = rules[i];
        const bool toggle = option.kind == MenuOption::Kind::Bool;
        ImGui::PushID("game_rules");
        if (!editing) {
            const std::string text = toggle ? i18n::tr(value ? "arcade.on" : "arcade.off")
                                            : std::to_string(value);
            nav_.row(key, title, scale, text.c_str(), false, RowKind::Disabled);
        } else if (toggle) {
            const auto edit = nav_.row(key, title, scale, i18n::tr(value ? "ui.on" : "ui.off"),
                                       true, RowKind::Bool);
            if (edit.delta || (edit.clear && value != static_cast<unsigned>(option.default_value))) {
                value = !value;
                action = LobbyAction::Rules;
            }
        } else if (number(nav_, scale, key, title, value, option.first, option.last,
                          option.default_value)) {
            action = LobbyAction::Rules;
        }
        ImGui::PopID();
    }

    ImGui::Separator();
    const auto* ready = room.local_ready ? label("Cancel Ready", "取消准备", "取消準備")
                                         : label("Ready", "准备", "準備");
    if (nav_.row("##ready", ready, scale, nullptr, false, RowKind::Action, room.connected))
        action = LobbyAction::Ready;
    const auto* back = host ? label("Disband Room", "解散房间", "解散房間")
                            : label("Leave Room", "离开房间", "離開房間");
    if (nav_.row("##back", back, scale))
        action = LobbyAction::Back;
    hint(host ? label("Both players must be ready to start", "双方准备后自动开始",
                      "雙方準備後自動開始")
              : label("The host sets the rules", "房间设置由房主调整", "房間設定由房主調整"));
}

void LobbyView::draw(float scale) {
    const auto size = ImGui::GetIO().DisplaySize;
    if (size.x <= 0 || size.y <= 0)
        return;
    if (paused_game) {
        ImGui::SetNextWindowBgAlpha(0.96f);
    } else {
        constexpr auto top = IM_COL32(14, 28, 53, 255);
        constexpr auto bottom = IM_COL32(4, 8, 19, 255);
        ImGui::GetBackgroundDrawList()->AddRectFilledMultiColor({0, 0}, size, top, top, bottom,
                                                                bottom);
    }
    const auto width = std::min(400.0f * scale, size.x * 0.94f);
    ImGui::SetNextWindowPos({size.x * 0.5f, size.y * 0.5f}, ImGuiCond_Always, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({width, 0}, ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints({width, 0}, {width, size.y * 0.96f});
    constexpr auto flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                           ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                           ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;
    const auto name = "##LanLobby" + std::to_string(static_cast<unsigned>(page));
    if (ImGui::Begin(name.c_str(), nullptr, flags)) {
        const bool opening = previous_ != page;
        const bool changed = opening || (page == LobbyPage::Room && connected_ != room.connected);
        if (changed) {
            // Don't put initial focus on Leave when the other player arrives.
            const bool can_edit = host && !room.local_ready;
            const int edits = 2 + static_cast<int>(definitions.size());
            nav_.select_on_open(page == LobbyPage::Room && room.connected && can_edit ? edits : 0);
        }
        previous_ = page;
        connected_ = room.connected;
        // In the address editor, Home and End move the caret, not the menu.
        const bool caret =
            page == LobbyPage::Join && ImGui::IsAnyItemActive() &&
            (ImGui::IsKeyPressed(ImGuiKey_Home) || ImGui::IsKeyPressed(ImGuiKey_End));
        nav_.begin(changed || caret, changed);
        switch (page) {
            case LobbyPage::Home:
                draw_home(scale);
                break;
            case LobbyPage::Join:
                draw_join(scale, opening);
                break;
            case LobbyPage::Room:
                draw_room(scale);
                break;
            case LobbyPage::Starting:
                heading(label("Starting Game", "正在开始游戏", "正在開始遊戲"));
                draw_centered_text(label("Synchronizing with the other player...",
                                         "正在与对方同步...", "正在與對方同步..."),
                                   kHintCol);
                break;
            case LobbyPage::Error:
                heading(label("Connection Error", "连接错误", "連線錯誤"));
                ImGui::TextWrapped("%s", error.c_str());
                ImGui::Spacing();
                if (nav_.row("##back", i18n::tr("ui.back"), scale))
                    action = LobbyAction::Back;
                break;
        }
        nav_.end();
    }
    ImGui::End();
}

}  // namespace dream::netplay
