#include <algorithm>

#include "dream/render/arcade_input.h"

#include "doctest.h"

using namespace dream::render;

TEST_CASE("legacy literal backslash survives migration with or without a second binding") {
    const auto map = ArcadeInputMap::from_text(R"(
[input]
p1_btn1 = "key:\, button:a"
p1_btn2 = "key:\"
p1_combo1_kbd = "key:\" # original format
)");
    CHECK(map.get_device_binding(ArcadeAction::P1Btn1, false).code == "\\");
    CHECK(map.get_device_binding(ArcadeAction::P1Btn1, true).code == "a");
    CHECK(map.get_device_binding(ArcadeAction::P1Btn2, false).code == "\\");
    CHECK(map.combos[0][1].kbd.code == "\\");
    CHECK(ArcadeInputMap::from_text(map.to_toml_input_section()).bindings == map.bindings);
}

TEST_CASE("partial mapped profiles inherit missing controls and respect explicit unbinds") {
    const auto map = ArcadeInputMap::from_text(R"(
[input]
p1_device = "first"
p2_device = "first"
p1_btn1 = "key:J, button:north"
[input.p1.first]
name = "Gamepad"
p1_btn2 = ""
p1_btn4 = "bad token"
[input.p2.first]
name = "Gamepad"
)");
    CHECK(map.selected_device[0] == "first");
    CHECK(map.selected_device[1].empty());
    CHECK(map.get_device_binding(ArcadeAction::P1Btn1, true).code == "north");
    CHECK_FALSE(map.get_device_binding(ArcadeAction::P1Btn2, true).bound());
    CHECK(map.get_device_binding(ArcadeAction::P1Btn4, true).code == "x");
    CHECK(map.get_device_binding(ArcadeAction::P1Start, true).code == "start");
}

TEST_CASE("the menu keeps a keyboard shortcut even after clearing or loading reserved keys") {
    constexpr auto action = ArcadeAction::SysMenu;
    for (const auto& value :
         {"", "button:guide", "key:F11", "key:F7", "key:F8", "key:escape", "invalid"}) {
        auto map = ArcadeInputMap::from_text(std::string("[input]\nsys_menu = \"") + value + "\"");
        CHECK(map.get_device_binding(action, false).code == "Tab");
    }
    auto map = ArcadeInputMap::from_text("[input]\nsys_menu = \"key:F11, key:F6, button:guide\"");
    CHECK(map.get_device_binding(action, false).code == "F6");
    map.clear_device_binding(action, false);
    CHECK(map.get_device_binding(action, false).code == "Tab");
    CHECK(map.get_device_binding(action, true).code == "guide");
}

TEST_CASE("save slot shortcuts are optional and persist per input device") {
    constexpr auto previous = ArcadeAction::SysSlotPrevious;
    constexpr auto next = ArcadeAction::SysSlotNext;
    auto map = ArcadeInputMap::from_text("[input]\nsys_pause = \"key:F6\"");
    CHECK(map[previous].empty());
    CHECK(map[next].empty());
    REQUIRE(map.select_device(2, "pad", "Controller", false));
    map.set_device_binding(previous, false, {BindSource::Key, "F4"});
    map.set_device_binding(next, true, {BindSource::Button, "x"});
    for (const auto& text : {map.to_text(), map.to_toml_input_section()}) {
        auto copy = ArcadeInputMap::from_text(text);
        CHECK(copy.get_device_binding(ArcadeAction::SysPause, false).code == "F6");
        CHECK(copy.get_device_binding(previous, false).code == "F4");
        copy.reset_system_defaults(false);
        CHECK(copy[previous].empty());
        CHECK(copy.get_device_binding(next, true).code == "x");
        copy.reset_system_defaults(true);
        CHECK(copy[next].empty());
    }
}

TEST_CASE("arcade device selection reserves pads per player but shares the keyboard") {
    auto map = ArcadeInputMap::defaults();
    CHECK(map.selected_device[0].empty());
    CHECK(map.selected_device[1].empty());
    CHECK_FALSE(map.select_device(-1, "bad", "", false));
    CHECK_FALSE(map.select_device(3, "bad", "", false));
    CHECK_FALSE(map.select_device(1, "bad.key", "", false));
    REQUIRE(map.select_device(0, "same_01", "Pad", false));
    CHECK_FALSE(map.select_device(1, "same_01", "Pad", false));
    CHECK(map.selected_device[1].empty());
    REQUIRE(map.select_device(1, "same_02", "Pad", false));
    REQUIRE(map.select_device(2, "same_01", "Pad", false));
    map.set_device_binding(ArcadeAction::SysMenu, true, {BindSource::Button, "guide"});
    map.set_device_binding(ArcadeAction::SysMenu, false, {BindSource::Key, "F4"});
    map.reset_system_defaults(false);
    CHECK(map.get_device_binding(ArcadeAction::SysMenu, false).text() == "key:Tab");
    CHECK(map.get_device_binding(ArcadeAction::SysMenu, true).text() == "button:guide");
    REQUIRE(map.select_device(2, "", "", false));
    CHECK_FALSE(map.get_device_binding(ArcadeAction::SysMenu, true).bound());
    REQUIRE(map.select_device(2, "same_01", "Pad", false));
    CHECK(map.get_device_binding(ArcadeAction::SysMenu, true).text() == "button:guide");
    map.reset_system_defaults(true);
    CHECK_FALSE(map.get_device_binding(ArcadeAction::SysMenu, true).bound());
    CHECK(map.get_device_binding(ArcadeAction::SysMenu, false).text() == "key:Tab");
}

TEST_CASE("editing direction bindings keeps button and stick input independent") {
    auto map = ArcadeInputMap::defaults();
    REQUIRE(map.select_device(0, "pad", "Pad", false));
    const auto a = ArcadeAction::P1Left;
    const Binding stick{BindSource::Axis, "rightx", -1};
    const Binding button{BindSource::Button, "west"};
    map.set_device_binding(a, true, stick);
    CHECK(map[a].size() == 3);
    map.set_device_binding(a, true, button);
    CHECK(map[a].size() == 3);
    CHECK(std::find(map[a].begin(), map[a].end(), stick) != map[a].end());
    CHECK(std::find(map[a].begin(), map[a].end(), button) != map[a].end());
    map.clear_device_binding(a, true);
    CHECK(map[a].size() == 1);
    CHECK(map.get_device_binding(a, false).text() == "key:A");
    map.reset_player_defaults(0, true);
    CHECK(map[a].size() == 3);
}

TEST_CASE("Delete toggles one row without disturbing another device, row, or player") {
    auto map = ArcadeInputMap::defaults();
    constexpr auto left = ArcadeAction::P1Left;
    constexpr auto other = ArcadeAction::P1Btn1;
    constexpr auto p2 = ArcadeAction::P2Left;
    map.set_device_binding(left, false, {BindSource::Key, "F"});
    map.set_device_binding(p2, false, {BindSource::Key, "Home"});
    REQUIRE(map.select_device(0, "pad-a", "A", false));
    map.clear_device_binding(left, true);
    map.set_device_binding(left, true, {BindSource::Button, "west"});
    REQUIRE(map.select_device(0, "pad-b", "B", false));
    map.set_device_binding(other, true, {BindSource::Button, "north"});
    map.toggle_default_binding(left, true);
    CHECK_FALSE(map.get_device_binding(left, true).bound());
    CHECK(map.get_device_binding(left, false).code == "F");
    map = ArcadeInputMap::from_text(map.to_toml_input_section());
    map.toggle_default_binding(left, true);
    REQUIRE(map[left].size() == 3);
    CHECK(map[left][1].text() == "button:dpleft");
    CHECK(map[left][2].text() == "axis:leftx-");
    CHECK(map.get_device_binding(other, true).code == "north");
    CHECK(map.get_device_binding(p2, false).code == "Home");
    REQUIRE(map.select_device(0, "", "", false));
    map.toggle_default_binding(left, false);
    CHECK_FALSE(map.get_device_binding(left, false).bound());
    map.toggle_default_binding(left, false);
    CHECK(map.get_device_binding(left, false).code == "A");
    REQUIRE(map.select_device(0, "pad-a", "A", false));
    CHECK(map.get_device_binding(left, true).code == "west");
}

TEST_CASE("Delete respects raw devices, unassigned pad shortcuts, and keyboard menu access") {
    auto map = ArcadeInputMap::defaults();
    constexpr auto action = ArcadeAction::P2Btn1;
    REQUIRE(map.select_device(1, "stick", "Stick", true));
    map.set_device_binding(action, true, {BindSource::Button, "raw_b4"});
    map.toggle_default_binding(action, true);
    map.toggle_default_binding(action, true);
    CHECK_FALSE(map.get_device_binding(action, true).bound());
    CHECK(map.get_device_binding(action, false).code == "Keypad 1");
    constexpr auto menu = ArcadeAction::SysMenu;
    map.set_device_binding(menu, false, {BindSource::Key, "F7"});
    map.toggle_default_binding(menu, false);
    CHECK(map.get_device_binding(menu, false).code == "Tab");
    map.toggle_default_binding(menu, false);
    CHECK(map.get_device_binding(menu, false).code == "Tab");
    map.toggle_default_binding(ArcadeAction::SysScreenshot, false);
    CHECK_FALSE(map.get_device_binding(ArcadeAction::SysScreenshot, false).bound());
    map.toggle_default_binding(ArcadeAction::SysScreenshot, false);
    CHECK(map.get_device_binding(ArcadeAction::SysScreenshot, false).code == "F12");
    REQUIRE(map.select_device(2, "pad", "Pad", false));
    map.set_device_binding(menu, true, {BindSource::Button, "guide"});
    map.toggle_default_binding(menu, true);
    map.toggle_default_binding(menu, true);
    CHECK_FALSE(map.get_device_binding(menu, true).bound());
    CHECK(map.get_device_binding(menu, false).code == "Tab");
}

TEST_CASE("profile migration retains the previous keyboard and pad layouts") {
    for (const auto& text :
         {"format = arcade_v1\np1_btn1 = key:Space, button:y\np1_combo0_mask = 5\n"
          "p1_combo0_kbd = key:Z\np1_combo0_pad = button:back\n",
          "[input]\np1_btn1 = \"key:Space, button:y\"\np1_combo0_mask = 5\n"
          "p1_combo0_kbd = \"key:Z\"\np1_combo0_pad = \"button:back\"\n"}) {
        auto map = ArcadeInputMap::from_text(text);
        CHECK(map.get_device_binding(ArcadeAction::P1Btn1, false).text() == "key:Space");
        map.combos[0][0].mask = 12;
        REQUIRE(map.select_device(0, "pad-a", "Controller", false));
        CHECK(map.get_device_binding(ArcadeAction::P1Btn1, true).text() == "button:y");
        CHECK(map.combos[0][0].pad.text() == "button:back");
        CHECK(map.combos[0][0].mask == 5);
        map.reset_combo_defaults(0, true);
        CHECK(map.combos[0][0].mask == 0);
        map = ArcadeInputMap::from_text(map.to_toml_input_section());
        REQUIRE(map.select_device(0, "", "", false));
        CHECK(map.combos[0][0].kbd.text() == "key:Z");
        CHECK(map.combos[0][0].mask == 12);
        REQUIRE(map.select_device(0, "pad-b", "Controller", false));
        CHECK(map.combos[0][0].mask == 5);
        REQUIRE(map.select_device(0, "pad-a", "Controller", false));
        CHECK(map.combos[0][0].mask == 0);
        CHECK_FALSE(map.combos[0][0].pad.bound());
    }
}

TEST_CASE("multiple saved profiles and active selections round trip without an SDL device") {
    auto map = ArcadeInputMap::defaults();
    map.set_device_binding(ArcadeAction::P1Btn1, false, {BindSource::Key, ","});
    map.set_device_binding(ArcadeAction::P2Btn1, false, {BindSource::Key, "\\"});
    REQUIRE(map.select_device(0, "mapped", "Controller", false));
    map.set_device_binding(ArcadeAction::P1Btn1, true, {BindSource::Button, "north"});
    map.combos[0][2].pad = {BindSource::Axis, "lefttrigger", 1};
    map.combos[0][2].mask = 0x26;
    const std::string name = "双人 \"USB\" #2 \\ Stick";
    REQUIRE(map.select_device(0, "stick_2", name, true));
    CHECK_FALSE(map.get_device_binding(ArcadeAction::P1Btn1, true).bound());
    CHECK_FALSE(map.combos[0][2].pad.bound());
    map.set_device_binding(ArcadeAction::P1Btn1, true, {BindSource::Button, "raw_b4"});
    map.set_device_binding(ArcadeAction::P1Up, true, {BindSource::Button, "raw_h0_up"});
    map.set_device_binding(ArcadeAction::P1Up, true, {BindSource::Axis, "raw_a1", -1});
    map.combos[0][2].pad = {BindSource::Button, "raw_b7"};
    map.combos[0][2].mask = 3;
    REQUIRE(map.select_device(1, "mapped", "Controller", false));
    REQUIRE(map.select_device(2, "mapped", "Controller", false));
    map.set_device_binding(ArcadeAction::SysMenu, true, {BindSource::Button, "guide"});
    for (const auto& text : {map.to_text(), map.to_toml_input_section()}) {
        auto copy = ArcadeInputMap::from_text(text);
        CHECK(copy.selected_device == map.selected_device);
        CHECK(copy.selected_name == map.selected_name);
        CHECK(copy.bindings == map.bindings);
        CHECK(copy.combos[0][2].pad.text() == "button:raw_b7");
        CHECK(copy.combos[0][2].mask == 3);
        copy.reset_player_defaults(0, true);
        CHECK_FALSE(copy.get_device_binding(ArcadeAction::P1Btn1, true).bound());
        CHECK(copy.get_device_binding(ArcadeAction::P1Btn1, false).text() == "key:,");
        REQUIRE(copy.select_device(1, "", "", false));
        REQUIRE(copy.select_device(0, "mapped", "Controller", false));
        CHECK(copy.get_device_binding(ArcadeAction::P1Btn1, true).text() == "button:north");
        CHECK(copy.combos[0][2].pad.text() == "axis:lefttrigger+");
        CHECK(copy.combos[0][2].mask == 0x26);
        CHECK(copy.get_device_binding(ArcadeAction::SysMenu, true).text() == "button:guide");
    }
}
