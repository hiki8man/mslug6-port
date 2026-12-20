#include "netplay/window_input.h"

#include "doctest.h"
#include "netplay/input.h"
#include <SDL3/SDL.h>

namespace dream::netplay {
namespace {

using render::ArcadeAction;
using render::ArcadeInputMap;
using render::BindSource;

struct WindowInput {
    render::Window window;
    boot::VideoQueue queue;

    WindowInput() {
        REQUIRE(SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE));
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        REQUIRE_MESSAGE(
            window.create("netplay input", 640, 480, false, 4.f / 3.f, render::Backend::Direct3D11),
            window.error());
        window.set_arcade_input(ArcadeInputMap::defaults());
        poll();
    }

    void poll() {
        REQUIRE(window.poll(false));
        publish_window_input(window, queue);
    }

    void tap(SDL_Scancode scan) const {
        SDL_Event event{};
        event.key.windowID = SDL_GetWindowID(window.sdl_window());
        event.key.scancode = scan;
        event.key.key = SDL_GetKeyFromScancode(scan, SDL_KMOD_NONE, false);
        for (bool down : {true, false}) {
            event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            event.key.down = down;
            REQUIRE(SDL_PushEvent(&event));
        }
    }
};

TEST_CASE_FIXTURE(WindowInput, "P1 mappings and one-poll taps survive one network sample") {
    auto map = ArcadeInputMap::defaults();
    map[ArcadeAction::P1Btn1] = {{BindSource::Key, "Q"}};
    map[ArcadeAction::P2Btn2] = {{BindSource::Key, "J"}};
    map.combos[0][0].kbd = {BindSource::Key, "V"};
    map.combos[0][0].mask = (1u << 2) | (1u << 5);
    window.set_arcade_input(map);
    poll();
    tap(SDL_SCANCODE_J);
    tap(SDL_SCANCODE_F2);
    tap(SDL_SCANCODE_F3);
    poll();
    CHECK(window.arcade_pressed(ArcadeAction::P2Btn2));
    CHECK(consume_window_input(queue) == 0);

    tap(SDL_SCANCODE_Q);
    tap(SDL_SCANCODE_V);
    tap(SDL_SCANCODE_1);
    tap(SDL_SCANCODE_5);
    poll();
    CHECK_FALSE(window.arcade_held(ArcadeAction::P1Btn1));
    poll();
    LocalInput local;
    auto read = [&] { return consume_window_input(queue); };
    const auto expected = coin | maple::kStart | maple::kA | maple::kC | maple::kZ;
    CHECK(local.sample(0, false, read) == expected);
    CHECK(local.sample(0, false, read) == expected);
    CHECK(local.sample(1, false, read) == 0);
}

TEST_CASE_FIXTURE(WindowInput, "focus loss discards buffered presses even within one poll") {
    tap(SDL_SCANCODE_5);
    poll();
    SDL_Event event{};
    event.window.windowID = SDL_GetWindowID(window.sdl_window());
    event.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    REQUIRE(SDL_PushEvent(&event));
    tap(SDL_SCANCODE_1);
    event.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
    REQUIRE(SDL_PushEvent(&event));
    poll();
    CHECK(consume_window_input(queue) == 0);
    poll();
    tap(SDL_SCANCODE_5);
    poll();
    CHECK(consume_window_input(queue) == coin);
    CHECK(consume_window_input(queue) == 0);
}

TEST_CASE_FIXTURE(WindowInput, "P1 pad reaches the SOCD owner unchanged and unplug clears taps") {
    SDL_VirtualJoystickDesc desc{};
    SDL_INIT_INTERFACE(&desc);
    desc.name = "Virtual netplay";
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.vendor_id = 0xaaa3;
    desc.product_id = 0x2201;
    desc.nbuttons = 15;
    desc.naxes = 6;
    const auto id = SDL_AttachVirtualJoystick(&desc);
    REQUIRE(id != 0);
    poll();
    auto map = ArcadeInputMap::defaults();
    for (const auto& info : window.input_devices())
        if (info.instance == id)
            REQUIRE(map.select_device(0, info.key, info.name, false));
    REQUIRE_FALSE(map.selected_device[0].empty());
    map[ArcadeAction::P1Btn1] = {{BindSource::Button, "south"}};
    window.set_arcade_input(map);
    poll();
    auto* pad = SDL_GetJoystickFromID(id);
    REQUIRE(pad);
    SDL_Event event{};
    event.gbutton.which = id;
    event.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
    for (bool down : {true, false}) {
        event.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
        event.gbutton.down = down;
        REQUIRE(SDL_PushEvent(&event));
    }
    poll();
    CHECK(consume_window_input(queue) == maple::kA);
    CHECK(consume_window_input(queue) == 0);
    tap(SDL_SCANCODE_5);
    REQUIRE(SDL_SetJoystickVirtualButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT, true));
    poll();
    LocalInput local;
    auto read = [&] { return consume_window_input(queue); };
    CHECK(local.sample(0, false, read) == maple::kLeft);
    REQUIRE(SDL_SetJoystickVirtualButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true));
    poll();
    CHECK(read() == (maple::kLeft | maple::kRight));
    CHECK(local.sample(1, false, read) == maple::kRight);
    REQUIRE(SDL_SetJoystickVirtualButton(pad, SDL_GAMEPAD_BUTTON_BACK, true));
    poll();
    REQUIRE(SDL_DetachVirtualJoystick(id));
    poll();
    CHECK(read() == 0);
}

}  // namespace
}  // namespace dream::netplay
