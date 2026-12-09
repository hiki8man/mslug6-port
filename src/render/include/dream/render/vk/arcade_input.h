#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "dream/render/input.h"

namespace dream::render::vk {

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
    Count
};

constexpr unsigned kArcadeActionCount = static_cast<unsigned>(ArcadeAction::Count);
constexpr unsigned kComboSlotCount = 4;

struct ComboSlot {
    Binding kbd{};
    Binding pad{};
    std::uint8_t mask = 0;  // bits 0..5 -> 按键1..按键6
};

enum class UiLanguage : std::uint8_t {
    En = 0,
    ZhHans = 1,
    ZhHant = 2,
};

const char* arcade_action_key(ArcadeAction a) noexcept;
const char* arcade_action_label(ArcadeAction a, UiLanguage lang = UiLanguage::En) noexcept;
bool arcade_action_from_key(std::string_view key, ArcadeAction& out) noexcept;
bool arcade_action_is_p2(ArcadeAction a) noexcept;

struct ArcadeInputMap {
    UiLanguage language = UiLanguage::En;
    std::array<std::vector<Binding>, kArcadeActionCount> bindings{};
    std::array<std::array<ComboSlot, kComboSlotCount>, 2> combos{};  // [0]=P1, [1]=P2

    std::vector<Binding>& operator[](ArcadeAction a) { return bindings[static_cast<unsigned>(a)]; }
    const std::vector<Binding>& operator[](ArcadeAction a) const {
        return bindings[static_cast<unsigned>(a)];
    }

    // Convenience accessors for the primary keyboard or gamepad binding of an action.
    Binding get_device_binding(ArcadeAction a, bool is_gamepad) const;
    void set_device_binding(ArcadeAction a, bool is_gamepad, const Binding& b);
    void clear_device_binding(ArcadeAction a, bool is_gamepad);

    void add_binding(ArcadeAction a, const Binding& b);
    void remove_binding(ArcadeAction a, std::size_t index);
    void reset_player_defaults(int player, bool is_gamepad);
    void reset_combo_defaults(int player, bool is_gamepad);
    void reset_game_defaults();
    void reset_system_defaults();

    static ArcadeInputMap defaults();
    std::string to_text() const;
    static ArcadeInputMap from_text(std::string_view text);
};

}  // namespace dream::render::vk
