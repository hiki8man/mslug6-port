#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "dream/render/input.h"

namespace dream::render {

enum class ArcadeAction : unsigned {
    // Player 1
    P1Up,
    P1Down,
    P1Left,
    P1Right,
    P1Btn1,
    P1Btn2,
    P1Btn3,
    P1Btn4,
    P1Btn5,
    P1Btn6,
    P1Start,
    P1Coin,
    // Player 2
    P2Up,
    P2Down,
    P2Left,
    P2Right,
    P2Btn1,
    P2Btn2,
    P2Btn3,
    P2Btn4,
    P2Btn5,
    P2Btn6,
    P2Start,
    P2Coin,
    // System / Emulator
    SysMenu,
    SysPause,
    SysTest,
    SysService,
    SysToggleFps,
    SysScreenshot,
    SysSlotPrevious,
    SysSlotNext,
    Count
};

constexpr unsigned kArcadeActionCount = static_cast<unsigned>(ArcadeAction::Count);
constexpr unsigned kComboSlotCount = 4;

struct ComboSlot {
    Binding kbd{};
    Binding pad{};
    std::uint8_t mask = 0;  // bits 0..5 -> 按键1..按键6
};

const char* arcade_action_key(ArcadeAction a) noexcept;
const char* arcade_action_label(ArcadeAction a) noexcept;
bool arcade_action_from_key(std::string_view key, ArcadeAction& out) noexcept;
bool arcade_action_is_p2(ArcadeAction a) noexcept;

struct ArcadeInputMap {
    std::string language = "en";
    std::array<std::vector<Binding>, kArcadeActionCount> bindings{};
    std::array<std::array<ComboSlot, kComboSlotCount>, 2> combos{};  // [0]=P1, [1]=P2

    // P1, P2 and system controls. Empty selects the keyboard. Only persistent
    // device keys belong here, never SDL instance IDs or enumeration positions.
    std::array<std::string, 3> selected_device{};
    std::array<std::string, 3> selected_name{};
    bool select_device(int slot, const std::string& key, const std::string& name, bool raw);

    std::vector<Binding>& operator[](ArcadeAction a) { return bindings[static_cast<unsigned>(a)]; }
    const std::vector<Binding>& operator[](ArcadeAction a) const {
        return bindings[static_cast<unsigned>(a)];
    }

    // Convenience accessors for the primary keyboard or gamepad binding of an action.
    Binding get_device_binding(ArcadeAction a, bool is_gamepad) const;
    void set_device_binding(ArcadeAction a, bool is_gamepad, const Binding& b);
    void clear_device_binding(ArcadeAction a, bool is_gamepad);
    // Delete clears a bound row, then restores only that row's default on the next press.
    void toggle_default_binding(ArcadeAction a, bool is_gamepad);

    void add_binding(ArcadeAction a, const Binding& b);
    void remove_binding(ArcadeAction a, std::size_t index);
    void reset_player_defaults(int player, bool is_gamepad);
    void reset_combo_defaults(int player, bool is_gamepad);
    void reset_game_defaults();
    void reset_system_defaults();
    void reset_system_defaults(bool is_gamepad);

    static ArcadeInputMap defaults();
    std::string to_text() const;
    std::string to_toml_input_section() const;
    static ArcadeInputMap from_text(std::string_view text);

private:
    struct PadProfile {
        std::string name;
        bool raw = false;
        std::map<ArcadeAction, std::vector<Binding>> buttons;
        std::array<Binding, kComboSlotCount> triggers{};
        std::array<std::uint8_t, kComboSlotCount> masks{};
    };
    // The active bindings above stay directly editable by the menu. While a
    // pad is active the empty entry backs up the keyboard view for that slot.
    std::array<std::map<std::string, PadProfile>, 3> profiles_;
    std::array<std::array<std::uint8_t, kComboSlotCount>, 2> legacy_pad_masks_{};
    void restore_default_binding(ArcadeAction a, bool is_gamepad);
    std::string serialize(bool toml) const;
};

}  // namespace dream::render
