#include "dream/render/arcade_input.h"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>

#include "dream/runtime/i18n.h"

namespace dream::render {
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
    {ArcadeAction::SysSlotPrevious, "sys_slot_previous", "action.sys_slot_previous"},
    {ArcadeAction::SysSlotNext, "sys_slot_next", "action.sys_slot_next"},
};
static_assert(sizeof(kMeta) / sizeof(kMeta[0]) == kArcadeActionCount);

std::string trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
    return std::string(s);
}

std::string read_value(std::string_view text) {
    // A device name may contain quotes, backslashes or '#'. Only treat '#'
    // as a comment outside the string.
    const std::string value = trim(text);
    if (value.starts_with('"')) {
        std::string parsed;
        for (std::size_t i = 1; i < value.size(); ++i) {
            if (value[i] == '"')
                return parsed;
            // Old [input] files wrote the backslash key literally, even just
            // before the closing quote. New files escape '\' and '"'.
            if (value[i] == '\\' && i + 1 < value.size() &&
                (value[i + 1] == '\\' ||
                 (value[i + 1] == '"' && value.find('"', i + 2) != std::string::npos)))
                ++i;
            parsed += value[i];
        }
    }
    return trim(std::string_view(value).substr(0, value.find('#')));
}

constexpr std::array<std::string_view, 3> kSlots{"p1", "p2", "sys"};

int action_slot(ArcadeAction action) {
    if (action >= ArcadeAction::SysMenu)
        return 2;
    return arcade_action_is_p2(action) ? 1 : 0;
}

bool valid_device_key(std::string_view id) {
    return id.find_first_not_of(
               "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-") ==
           std::string_view::npos;
}

std::vector<Binding> parse_bindings(std::string_view text, bool pad_only) {
    std::vector<Binding> result;
    while (!text.empty()) {
        auto end = text.find(',');
        // The SDL name of the keyboard comma key is itself a comma.
        if (end != std::string_view::npos && trim(text.substr(0, end)) == "key:")
            end = text.find(',', end + 1);
        Binding binding;
        if (Binding::parse(trim(text.substr(0, end)), binding) &&
            (!pad_only || binding.source != BindSource::Key))
            result.push_back(std::move(binding));
        if (end == std::string_view::npos)
            break;
        text.remove_prefix(end + 1);
    }
    return result;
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

bool ArcadeInputMap::select_device(int slot, const std::string& key, const std::string& name,
                                   bool raw) {
    if (slot < 0 || slot >= 3 || !valid_device_key(key))
        return false;
    if (slot < 2 && !key.empty() && key == selected_device[1 - slot])
        return false;
    if (key == selected_device[slot]) {
        if (!key.empty())
            selected_name[slot] = name;
        return true;
    }

    auto& bank = profiles_[slot];
    auto& old = bank[selected_device[slot]];
    old.name = selected_name[slot];
    for (const auto& meta : kMeta) {
        if (action_slot(meta.action) != slot)
            continue;
        auto& saved = old.buttons[meta.action];
        saved.clear();
        for (const auto& binding : (*this)[meta.action]) {
            if (binding.source != BindSource::Key)
                saved.push_back(binding);
        }
    }
    if (slot < 2) {
        for (unsigned i = 0; i < kComboSlotCount; ++i) {
            old.triggers[i] = combos[slot][i].pad;
            old.masks[i] = combos[slot][i].mask;
        }
    }

    auto [it, created] = bank.try_emplace(key);
    auto& next = it->second;
    if (!raw && !key.empty()) {
        // The pre-profile file had one shared pad layout. Use that as the
        // initial template for mapped controllers only. Raw indices are local
        // to each device and must be learned from scratch.
        const auto& seed = bank.at("");
        // Fill missing actions in a partial profile, but respect explicitly
        // empty bindings written when the player cleared a button.
        for (const auto& [action, list] : seed.buttons) next.buttons.try_emplace(action, list);
        if (created && slot < 2) {
            next.triggers = seed.triggers;
            next.masks = legacy_pad_masks_[slot];
        }
    }
    next.raw = !key.empty() && raw;
    next.name = key.empty() ? std::string{} : name;
    selected_device[slot] = key;
    selected_name[slot] = next.name;
    for (const auto& meta : kMeta) {
        if (action_slot(meta.action) != slot)
            continue;
        auto& dst = (*this)[meta.action];
        std::erase_if(dst, [](const Binding& b) { return b.source != BindSource::Key; });
        if (const auto b = next.buttons.find(meta.action); b != next.buttons.end())
            dst.insert(dst.end(), b->second.begin(), b->second.end());
    }
    if (slot < 2) {
        for (unsigned i = 0; i < kComboSlotCount; ++i) {
            combos[slot][i].pad = next.triggers[i];
            combos[slot][i].mask = next.masks[i];
        }
    }
    return true;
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
    // A direction can have a D-pad/hat and an analog stick at the same time.
    // Clearing it explicitly still removes both.
    const bool direction =
        a <= ArcadeAction::P1Right || (a >= ArcadeAction::P2Up && a <= ArcadeAction::P2Right);
    std::erase_if(list, [&](const Binding& item) {
        if (is_gamepad && direction && b.bound())
            return item.source == b.source;
        return (item.source != BindSource::Key) == is_gamepad;
    });
    if (b.bound())
        list.push_back(b);
}

void ArcadeInputMap::clear_device_binding(ArcadeAction a, bool is_gamepad) {
    // Always keep a route to settings, even with a disconnected system pad.
    const bool menu = !is_gamepad && a == ArcadeAction::SysMenu;
    set_device_binding(a, is_gamepad, menu ? key("Tab") : Binding{});
}

void ArcadeInputMap::restore_default_binding(ArcadeAction a, bool is_gamepad) {
    clear_device_binding(a, is_gamepad);
    if (is_gamepad) {
        const int slot = action_slot(a);
        const auto& bank = profiles_[slot];
        const auto it = bank.find(selected_device[slot]);
        if (it != bank.end() && it->second.raw)
            return;
    }
    // A default direction includes both a D-pad button and a stick axis.
    static const auto def = ArcadeInputMap::defaults();
    for (const auto& binding : def[a]) {
        if ((binding.source != BindSource::Key) == is_gamepad)
            add_binding(a, binding);
    }
}

void ArcadeInputMap::toggle_default_binding(ArcadeAction a, bool is_gamepad) {
    if (get_device_binding(a, is_gamepad).bound())
        clear_device_binding(a, is_gamepad);
    else
        restore_default_binding(a, is_gamepad);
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
    if (player < 0 || player >= 2)
        return;
    const unsigned base =
        static_cast<unsigned>(player == 0 ? ArcadeAction::P1Up : ArcadeAction::P2Up);
    for (unsigned i = 0; i < 12; ++i)
        restore_default_binding(static_cast<ArcadeAction>(base + i), is_gamepad);
}

void ArcadeInputMap::reset_combo_defaults(int player, bool is_gamepad) {
    if (player < 0 || player >= 2)
        return;
    for (unsigned c = 0; c < kComboSlotCount; ++c) {
        if (is_gamepad)
            combos[player][c].pad = Binding{};
        else
            combos[player][c].kbd = Binding{};
        if (is_gamepad == !selected_device[player].empty())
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
    (*this)[ArcadeAction::SysSlotPrevious].clear();
    (*this)[ArcadeAction::SysSlotNext].clear();
}

void ArcadeInputMap::reset_system_defaults(bool is_gamepad) {
    for (const auto& meta : kMeta) {
        if (action_slot(meta.action) == 2)
            restore_default_binding(meta.action, is_gamepad);
    }
}

ArcadeInputMap ArcadeInputMap::defaults() {
    ArcadeInputMap map;
    map.reset_game_defaults();
    map.reset_system_defaults();
    return map;
}

std::string ArcadeInputMap::to_text() const {
    return serialize(false);
}

std::string ArcadeInputMap::to_toml_input_section() const {
    return serialize(true);
}

std::string ArcadeInputMap::serialize(bool toml) const {
    // Write the same base layout regardless of which controller happens to be
    // active. Switching a copy back to keyboard saves all edits in its profiles.
    ArcadeInputMap base = *this;
    for (int slot = 0; slot < 3; ++slot) base.select_device(slot, "", "", false);

    std::ostringstream o;
    if (toml)
        o << "[input]\n";
    else
        o << "# Arcade input bindings.\nformat = arcade_v1\nlanguage = "
          << (language.empty() ? "en" : language) << "\n\n";

    auto field = [&](std::string_view k, const std::string& val) {
        o << k << " = ";
        if (toml || val.find('#') != std::string::npos)
            o << std::quoted(val);
        else
            o << val;
        o << '\n';
    };
    auto write_action = [&](ArcadeAction action, const std::vector<Binding>& list) {
        std::string val;
        for (const auto& binding : list) {
            if (!val.empty())
                val += ", ";
            val += binding.text();
        }
        field(arcade_action_key(action), val);
    };

    for (int slot = 0; slot < 3; ++slot)
        field(std::string(kSlots[slot]) + "_device", selected_device[slot]);
    for (const auto& meta : kMeta) write_action(meta.action, base[meta.action]);
    for (int p = 0; p < 2; ++p) {
        for (unsigned c = 0; c < kComboSlotCount; ++c) {
            const auto prefix = std::string(kSlots[p]) + "_combo" + std::to_string(c);
            const auto& slot = base.combos[p][c];
            field(prefix + "_kbd", slot.kbd.text());
            field(prefix + "_pad", slot.pad.text());
            o << prefix << "_mask = " << (slot.mask & 0x3Fu) << '\n';
            o << prefix << "_pad_mask = " << (legacy_pad_masks_[p][c] & 0x3Fu) << '\n';
        }
    }
    for (int slot = 0; slot < 3; ++slot) {
        for (const auto& [id, profile] : base.profiles_[slot]) {
            if (id.empty())
                continue;
            o << "\n[input." << kSlots[slot] << "." << id << "]\n";
            std::string name = profile.name;
            for (char& ch : name)
                if (static_cast<unsigned char>(ch) < 0x20 || ch == 0x7f)
                    ch = ' ';
            o << "name = " << std::quoted(name) << '\n';
            o << "raw = " << (profile.raw ? "true" : "false") << '\n';
            for (const auto& [action, list] : profile.buttons) write_action(action, list);
            if (slot == 2)
                continue;
            for (unsigned c = 0; c < kComboSlotCount; ++c) {
                const auto prefix = std::string(kSlots[slot]) + "_combo" + std::to_string(c);
                field(prefix + "_pad", profile.triggers[c].text());
                o << prefix << "_mask = " << (profile.masks[c] & 0x3Fu) << '\n';
            }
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
    std::array<std::string, 3> requested{};
    std::array<std::array<bool, kComboSlotCount>, 2> pad_masks_read{};
    PadProfile* profile = nullptr;
    int owner = -1;
    while (std::getline(in, line)) {
        const std::string s = trim(line);
        if (s.empty() || s.front() == '#')
            continue;
        if (s.front() == '[') {
            const auto end = s.find(']');
            section = trim(std::string_view(s).substr(1, end - 1));
            profile = nullptr;
            owner = -1;
            for (int slot = 0; slot < 3; ++slot) {
                const auto prefix = "input." + std::string(kSlots[slot]) + ".";
                if (!section.starts_with(prefix))
                    continue;
                const std::string id = section.substr(prefix.size());
                if (!id.empty() && valid_device_key(id)) {
                    profile = &out.profiles_[slot][id];
                    owner = slot;
                }
                break;
            }
            continue;
        }
        const auto eq = s.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = trim(std::string_view(s).substr(0, eq));
        const std::string v = read_value(std::string_view(s).substr(eq + 1));
        if (section.empty() && k == "format" && v == "arcade_v1") {
            recognized_legacy = true;
            continue;
        }
        if (section == "general") {
            if (k == "language" && !v.empty())
                out.language = v;
            continue;
        }
        if (!profile && section != "input" && !(section.empty() && recognized_legacy))
            continue;
        if (!profile) {
            if (k == "language" && !v.empty())
                out.language = v;
            for (int slot = 0; slot < 3; ++slot) {
                if (k == std::string(kSlots[slot]) + "_device")
                    requested[slot] = v;
            }
        } else if (k == "name") {
            profile->name = v;
        } else if (k == "raw") {
            profile->raw = v == "true";
        }

        // Parse combo keys: p[12]_combo[0-3]_(kbd|pad|mask|pad_mask).
        if (k.size() >= 13 && k[0] == 'p' && (k[1] == '1' || k[1] == '2') &&
            k.compare(2, 6, "_combo") == 0 && k[8] >= '0' &&
            k[8] < '0' + static_cast<char>(kComboSlotCount) && k[9] == '_') {
            const int p = k[1] - '1';
            if (profile && owner != p)
                continue;
            const unsigned c = k[8] - '0';
            const std::string_view field = std::string_view(k).substr(10);
            if (field == "kbd" || field == "pad") {
                Binding b;
                if (!Binding::parse(v, b))
                    b = {};
                if (field == "kbd" && !profile)
                    out.combos[p][c].kbd = b;
                else if (field == "pad")
                    (profile ? profile->triggers[c] : out.combos[p][c].pad) = b;
            } else if (field == "mask" || (field == "pad_mask" && !profile)) {
                try {
                    const auto mask = static_cast<std::uint8_t>(std::stoul(v) & 0x3Fu);
                    if (field == "pad_mask") {
                        out.legacy_pad_masks_[p][c] = mask;
                        pad_masks_read[p][c] = true;
                    } else {
                        (profile ? profile->masks[c] : out.combos[p][c].mask) = mask;
                    }
                } catch (...) {
                }
            }
            continue;
        }

        ArcadeAction action{};
        if (!arcade_action_from_key(k, action))
            continue;
        auto parsed = parse_bindings(v, profile != nullptr);
        if (!v.empty() && parsed.empty())
            continue;
        if (!profile)
            out[action] = std::move(parsed);
        else if (owner == action_slot(action))
            profile->buttons[action] = std::move(parsed);
    }
    auto& menu = out[ArcadeAction::SysMenu];
    std::erase_if(menu, [](const Binding& binding) {
        if (binding.source != BindSource::Key)
            return false;
        std::string code = binding.code;
        for (auto& ch : code) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        return code == "escape" || code == "esc" || code == "f11" || code == "f7" || code == "f8";
    });
    if (!out.get_device_binding(ArcadeAction::SysMenu, false).bound())
        menu.push_back(key("Tab"));
    // Old files had a shared keyboard/pad mask. Preserve it for any existing
    // pad trigger before allowing either side to be edited independently.
    for (int p = 0; p < 2; ++p) {
        for (unsigned c = 0; c < kComboSlotCount; ++c) {
            if (!pad_masks_read[p][c] && out.combos[p][c].pad.bound())
                out.legacy_pad_masks_[p][c] = out.combos[p][c].mask;
        }
    }
    for (int slot = 0; slot < 3; ++slot) {
        const auto it = out.profiles_[slot].find(requested[slot]);
        if (it != out.profiles_[slot].end())
            out.select_device(slot, it->first, it->second.name, it->second.raw);
    }
    return out;
}

}  // namespace dream::render
