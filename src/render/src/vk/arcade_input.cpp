#include "dream/render/vk/arcade_input.h"

#include <algorithm>
#include <cctype>
#include <sstream>

#include "dream/runtime/i18n.h"

namespace dream::render::vk {
namespace {

struct ActionMeta {
    ArcadeAction action;
    const char* key;
    const char* i18n_key;
};

constexpr ActionMeta kMeta[] = {
    {ArcadeAction::P1Up, "p1_up", "action.up"},
    {ArcadeAction::P1Down, "p1_down", "action.down"},
    {ArcadeAction::P1Left, "p1_left", "action.left"},
    {ArcadeAction::P1Right, "p1_right", "action.right"},
    {ArcadeAction::P1Btn1, "p1_btn1", "action.btn1"},
    {ArcadeAction::P1Btn2, "p1_btn2", "action.btn2"},
    {ArcadeAction::P1Btn3, "p1_btn3", "action.btn3"},
    {ArcadeAction::P1Btn4, "p1_btn4", "action.btn4"},
    {ArcadeAction::P1Btn5, "p1_btn5", "action.btn5"},
    {ArcadeAction::P1Btn6, "p1_btn6", "action.btn6"},
    {ArcadeAction::P1Start, "p1_start", "action.start"},
    {ArcadeAction::P1Coin, "p1_coin", "action.coin"},

    {ArcadeAction::P2Up, "p2_up", "action.up"},
    {ArcadeAction::P2Down, "p2_down", "action.down"},
    {ArcadeAction::P2Left, "p2_left", "action.left"},
    {ArcadeAction::P2Right, "p2_right", "action.right"},
    {ArcadeAction::P2Btn1, "p2_btn1", "action.btn1"},
    {ArcadeAction::P2Btn2, "p2_btn2", "action.btn2"},
    {ArcadeAction::P2Btn3, "p2_btn3", "action.btn3"},
    {ArcadeAction::P2Btn4, "p2_btn4", "action.btn4"},
    {ArcadeAction::P2Btn5, "p2_btn5", "action.btn5"},
    {ArcadeAction::P2Btn6, "p2_btn6", "action.btn6"},
    {ArcadeAction::P2Start, "p2_start", "action.start"},
    {ArcadeAction::P2Coin, "p2_coin", "action.coin"},

    {ArcadeAction::SysMenu, "sys_menu", "action.sys_menu"},
    {ArcadeAction::SysPause, "sys_pause", "action.sys_pause"},
    {ArcadeAction::SysTest, "sys_test", "action.sys_test"},
    {ArcadeAction::SysService, "sys_service", "action.sys_service"},
    {ArcadeAction::SysToggleFps, "sys_fps", "action.sys_fps"},
    {ArcadeAction::SysScreenshot, "sys_screenshot", "action.sys_screenshot"},
};
static_assert(sizeof(kMeta) / sizeof(kMeta[0]) == kArcadeActionCount);

std::string trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return std::string(s);
}

std::string unquote(std::string s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
        return s.substr(1, s.size() - 2);
    return s;
}

Binding key(const char* name) {
    return Binding{BindSource::Key, name, 1};
}
Binding btn(const char* name) {
    return Binding{BindSource::Button, name, 1};
}
Binding axis(const char* name, int sign) {
    return Binding{BindSource::Axis, name, sign};
}

}  // namespace

const char* arcade_action_key(ArcadeAction a) noexcept {
    return kMeta[static_cast<unsigned>(a)].key;
}

const char* arcade_action_label(ArcadeAction a) noexcept {
    return dream::i18n::tr(kMeta[static_cast<unsigned>(a)].i18n_key);
}

bool arcade_action_from_key(std::string_view k, ArcadeAction& out) noexcept {
    for (const auto& m : kMeta) {
        if (k == m.key) {
            out = m.action;
            return true;
        }
    }
    return false;
}

bool arcade_action_is_p2(ArcadeAction a) noexcept {
    const unsigned idx = static_cast<unsigned>(a);
    return idx >= static_cast<unsigned>(ArcadeAction::P2Up) &&
           idx <= static_cast<unsigned>(ArcadeAction::P2Coin);
}

Binding ArcadeInputMap::get_device_binding(ArcadeAction a, bool is_gamepad) const {
    for (const auto& b : (*this)[a]) {
        const bool pad = b.source != BindSource::Key;
        if (pad == is_gamepad)
            return b;
    }
    return {};
}

void ArcadeInputMap::set_device_binding(ArcadeAction a, bool is_gamepad, const Binding& b) {
    auto& list = (*this)[a];
    list.erase(std::remove_if(list.begin(), list.end(),
                              [is_gamepad](const Binding& item) {
                                  return (item.source != BindSource::Key) == is_gamepad;
                              }),
               list.end());
    if (b.bound())
        list.push_back(b);
}

void ArcadeInputMap::clear_device_binding(ArcadeAction a, bool is_gamepad) {
    set_device_binding(a, is_gamepad, Binding{});
}

void ArcadeInputMap::add_binding(ArcadeAction a, const Binding& b) {
    if (!b.bound())
        return;
    auto& list = (*this)[a];
    if (std::find(list.begin(), list.end(), b) == list.end())
        list.push_back(b);
}

void ArcadeInputMap::remove_binding(ArcadeAction a, std::size_t index) {
    auto& list = (*this)[a];
    if (index < list.size())
        list.erase(list.begin() + static_cast<std::ptrdiff_t>(index));
}

void ArcadeInputMap::reset_player_defaults(int player, bool is_gamepad) {
    const ArcadeInputMap def = ArcadeInputMap::defaults();
    const unsigned base =
        static_cast<unsigned>(player == 0 ? ArcadeAction::P1Up : ArcadeAction::P2Up);
    for (unsigned i = 0; i < 12; ++i) {
        const auto a = static_cast<ArcadeAction>(base + i);
        auto& dst = (*this)[a];
        dst.erase(std::remove_if(dst.begin(), dst.end(),
                                 [is_gamepad](const Binding& item) {
                                     return (item.source != BindSource::Key) == is_gamepad;
                                 }),
                  dst.end());
        for (const auto& b : def[a]) {
            if ((b.source != BindSource::Key) == is_gamepad)
                dst.push_back(b);
        }
    }
}

void ArcadeInputMap::reset_combo_defaults(int player, bool is_gamepad) {
    if (player < 0 || player >= 2)
        return;
    for (unsigned c = 0; c < kComboSlotCount; ++c) {
        if (is_gamepad)
            combos[player][c].pad = Binding{};
        else
            combos[player][c].kbd = Binding{};
        if (!combos[player][c].kbd.bound() && !combos[player][c].pad.bound())
            combos[player][c].mask = 0;
    }
}

void ArcadeInputMap::reset_game_defaults() {
    (*this)[ArcadeAction::P1Up] = {key("W"), btn("dpup"), axis("lefty", -1)};
    (*this)[ArcadeAction::P1Down] = {key("S"), btn("dpdown"), axis("lefty", 1)};
    (*this)[ArcadeAction::P1Left] = {key("A"), btn("dpleft"), axis("leftx", -1)};
    (*this)[ArcadeAction::P1Right] = {key("D"), btn("dpright"), axis("leftx", 1)};
    (*this)[ArcadeAction::P1Btn1] = {key("J"), btn("a")};
    (*this)[ArcadeAction::P1Btn2] = {key("K"), btn("b")};
    (*this)[ArcadeAction::P1Btn3] = {key("L"), axis("lefttrigger", 1)};
    (*this)[ArcadeAction::P1Btn4] = {key("U"), btn("x")};
    (*this)[ArcadeAction::P1Btn5] = {key("I"), btn("y")};
    (*this)[ArcadeAction::P1Btn6] = {key("O"), axis("righttrigger", 1)};
    (*this)[ArcadeAction::P1Start] = {key("1"), btn("start")};
    (*this)[ArcadeAction::P1Coin] = {key("5"), btn("back")};

    (*this)[ArcadeAction::P2Up] = {key("Up"), btn("dpup"), axis("lefty", -1)};
    (*this)[ArcadeAction::P2Down] = {key("Down"), btn("dpdown"), axis("lefty", 1)};
    (*this)[ArcadeAction::P2Left] = {key("Left"), btn("dpleft"), axis("leftx", -1)};
    (*this)[ArcadeAction::P2Right] = {key("Right"), btn("dpright"), axis("leftx", 1)};
    (*this)[ArcadeAction::P2Btn1] = {key("Keypad 1"), btn("a")};
    (*this)[ArcadeAction::P2Btn2] = {key("Keypad 2"), btn("b")};
    (*this)[ArcadeAction::P2Btn3] = {key("Keypad 3"), axis("lefttrigger", 1)};
    (*this)[ArcadeAction::P2Btn4] = {key("Keypad 4"), btn("x")};
    (*this)[ArcadeAction::P2Btn5] = {key("Keypad 5"), btn("y")};
    (*this)[ArcadeAction::P2Btn6] = {key("Keypad 6"), axis("righttrigger", 1)};
    (*this)[ArcadeAction::P2Start] = {key("2"), btn("start")};
    (*this)[ArcadeAction::P2Coin] = {key("6"), btn("back")};

    for (auto& pc : combos)
        for (auto& slot : pc) slot = ComboSlot{};
}

void ArcadeInputMap::reset_system_defaults() {
    (*this)[ArcadeAction::SysMenu] = {key("Tab")};
    (*this)[ArcadeAction::SysPause] = {key("`")};
    (*this)[ArcadeAction::SysTest] = {key("F3")};
    (*this)[ArcadeAction::SysService] = {key("F2")};
    (*this)[ArcadeAction::SysToggleFps] = {key("F10")};
    (*this)[ArcadeAction::SysScreenshot] = {key("F12")};
}

ArcadeInputMap ArcadeInputMap::defaults() {
    ArcadeInputMap map;
    map.reset_game_defaults();
    map.reset_system_defaults();
    return map;
}

std::string ArcadeInputMap::to_text() const {
    std::ostringstream o;
    o << "# Metal Slug 6 input bindings.\n"
      << "format = arcade_v1\n"
      << "language = " << (language.empty() ? "en" : language) << "\n\n";
    for (unsigned i = 0; i < kArcadeActionCount; ++i) {
        const auto a = static_cast<ArcadeAction>(i);
        o << arcade_action_key(a) << " = ";
        const auto& list = (*this)[a];
        for (std::size_t j = 0; j < list.size(); ++j) {
            if (j > 0)
                o << ", ";
            o << list[j].text();
        }
        o << "\n";
    }
    o << "\n";
    for (int p = 0; p < 2; ++p) {
        for (unsigned c = 0; c < kComboSlotCount; ++c) {
            const auto& slot = combos[p][c];
            o << "p" << (p + 1) << "_combo" << c << "_kbd = " << slot.kbd.text() << "\n";
            o << "p" << (p + 1) << "_combo" << c << "_pad = " << slot.pad.text() << "\n";
            o << "p" << (p + 1) << "_combo" << c
              << "_mask = " << static_cast<unsigned>(slot.mask & 0x3Fu) << "\n";
        }
    }
    return o.str();
}

std::string ArcadeInputMap::to_toml_input_section() const {
    std::ostringstream o;
    o << "[input]\n";
    for (unsigned i = 0; i < kArcadeActionCount; ++i) {
        const auto a = static_cast<ArcadeAction>(i);
        o << arcade_action_key(a) << " = \"";
        const auto& list = (*this)[a];
        for (std::size_t j = 0; j < list.size(); ++j) {
            if (j > 0)
                o << ", ";
            o << list[j].text();
        }
        o << "\"\n";
    }
    for (int p = 0; p < 2; ++p) {
        for (unsigned c = 0; c < kComboSlotCount; ++c) {
            const auto& slot = combos[p][c];
            o << "p" << (p + 1) << "_combo" << c << "_kbd = \"" << slot.kbd.text() << "\"\n";
            o << "p" << (p + 1) << "_combo" << c << "_pad = \"" << slot.pad.text() << "\"\n";
            o << "p" << (p + 1) << "_combo" << c
              << "_mask = " << static_cast<unsigned>(slot.mask & 0x3Fu) << "\n";
        }
    }
    return o.str();
}

ArcadeInputMap ArcadeInputMap::from_text(std::string_view text) {
    ArcadeInputMap out = ArcadeInputMap::defaults();
    std::istringstream in{std::string(text)};
    std::string line;
    bool recognized_legacy = false;
    std::string section;
    while (std::getline(in, line)) {
        const auto hash = line.find('#');
        if (hash != std::string::npos)
            line.resize(hash);
        const std::string s = trim(line);
        if (s.empty())
            continue;
        if (s.front() == '[' && s.back() == ']') {
            section = trim(std::string_view(s).substr(1, s.size() - 2));
            continue;
        }
        const auto eq = s.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = trim(std::string_view(s).substr(0, eq));
        const std::string v = unquote(trim(std::string_view(s).substr(eq + 1)));
        if (section.empty() && k == "format" && v == "arcade_v1") {
            recognized_legacy = true;
            continue;
        }
        if (section == "general") {
            if (k == "language" && !v.empty())
                out.language = v;
            continue;
        }
        if (!recognized_legacy && section != "input")
            continue;

        if (k == "language" && !v.empty()) {
            out.language = v;
            continue;
        }

        // Parse combo keys: p[12]_combo[0-3]_(kbd|pad|mask)
        if (k.size() >= 13 && k[0] == 'p' && (k[1] == '1' || k[1] == '2') &&
            k.compare(2, 6, "_combo") == 0 && k[8] >= '0' &&
            k[8] < '0' + static_cast<char>(kComboSlotCount) && k[9] == '_') {
            const int p = k[1] - '1';
            const unsigned c = static_cast<unsigned>(k[8] - '0');
            const std::string_view field = std::string_view(k).substr(10);
            if (field == "kbd") {
                Binding b;
                out.combos[p][c].kbd = (!v.empty() && Binding::parse(v, b)) ? b : Binding{};
            } else if (field == "pad") {
                Binding b;
                out.combos[p][c].pad = (!v.empty() && Binding::parse(v, b)) ? b : Binding{};
            } else if (field == "mask") {
                try {
                    out.combos[p][c].mask = static_cast<std::uint8_t>(std::stoul(v) & 0x3Fu);
                } catch (...) {
                }
            }
            continue;
        }

        ArcadeAction action{};
        if (!arcade_action_from_key(k, action))
            continue;
        std::vector<Binding> parsed;
        std::size_t start = 0;
        while (start < v.size()) {
            const auto comma = v.find(',', start);
            const std::string token =
                trim(comma == std::string::npos ? std::string_view(v).substr(start)
                                                : std::string_view(v).substr(start, comma - start));
            Binding b;
            if (!token.empty() && Binding::parse(token, b))
                parsed.push_back(std::move(b));
            if (comma == std::string::npos)
                break;
            start = comma + 1;
        }
        out[action] = std::move(parsed);
    }
    return out;
}

}  // namespace dream::render::vk
