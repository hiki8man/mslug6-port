#include "netplay/window_input.h"

#include "boot/boot.h"
#include "boot/boot_video.h"
#include "boot/session.h"
#include "doctest.h"
#include "netplay/input.h"
#include <SDL3/SDL.h>

namespace dream::netplay {
namespace {

using render::ArcadeAction;
using render::ArcadeInputMap;
using render::BindSource;

TEST_CASE("lobby cancellation keeps the board and confirmed matches clear the offline clock") {
    boot::BootSession session;
    boot::Live live(session.window);
    boot::GameProfile game{};
    CHECK(game.audio_menu() == AudioMenu::Hidden);
    game.show_master_volume = true;
    CHECK(game.audio_menu() == AudioMenu::Master);
    session.show_fps = true;
    unsigned played = 0;
    session.open_lobby = [&](boot::Live&, const std::string& mode, boot::StartMatch& pending) {
        if (mode == "empty")
            return boot::LobbyExit::Start;
        pending = [&](render::Window&, const char*, const boot::GameProfile&) {
            ++played;
            return true;
        };
        return mode == "cancel" ? boot::LobbyExit::Resume : boot::LobbyExit::Start;
    };
    for (unsigned i = 1; i <= 10; ++i) {
        session.rtc_seconds = i;
        session.prior_frames = session.prior_cycles = i;
        CHECK(session.visit(live, "cancel") == boot::LobbyExit::Resume);
        CHECK_FALSE(session.start_match);
        CHECK(session.rtc_seconds == i);
        CHECK(session.visit(live, "empty") == boot::LobbyExit::Resume);
        REQUIRE(session.visit(live, "start") == boot::LobbyExit::Start);
        auto match = std::exchange(session.start_match, {});
        session.leave_offline();
        CHECK_FALSE(session.rtc_seconds);
        CHECK(session.prior_frames == 0);
        CHECK(session.prior_cycles == 0);
        CHECK(session.show_fps.value_or(false));
        REQUIRE(match(session.window, "test", game));
        CHECK(played == i);
    }
}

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

TEST_CASE_FIXTURE(WindowInput, "one-poll keyboard taps never become gameplay input") {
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
    CHECK(read_window_input(queue) == 0);

    tap(SDL_SCANCODE_Q);
    tap(SDL_SCANCODE_V);
    tap(SDL_SCANCODE_1);
    tap(SDL_SCANCODE_5);
    poll();
    CHECK_FALSE(window.arcade_held(ArcadeAction::P1Btn1));
    CHECK_FALSE(window.arcade_pressed(ArcadeAction::P1Btn1));
    CHECK(read_window_input(queue) == 0);
    poll();
    CHECK(read_window_input(queue) == 0);
}

TEST_CASE_FIXTURE(WindowInput, "focus loss clears held input before rearming the panel") {
    maple::ControllerState down;
    down.buttons ^= maple::kA;
    queue.publish_input(down, {}, true, false);
    CHECK(read_window_input(queue) == (coin | maple::kA));
    SDL_Event event{};
    event.window.windowID = SDL_GetWindowID(window.sdl_window());
    event.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    REQUIRE(SDL_PushEvent(&event));
    tap(SDL_SCANCODE_1);
    event.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
    REQUIRE(SDL_PushEvent(&event));
    poll();
    CHECK_FALSE(window.arcade_active(0));
    CHECK(read_window_input(queue) == 0);
    poll();  // Re-arm from the current device state without a synthetic press.
    CHECK_FALSE(window.arcade_active(0));
    CHECK(read_window_input(queue) == 0);
    poll();
    CHECK(window.arcade_active(0));
    CHECK(read_window_input(queue) == 0);
}

TEST_CASE_FIXTURE(WindowInput, "P1 pad samples across frame retries, SOCD and disconnect") {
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
    map.combos[0][0].pad = {BindSource::Button, "rightshoulder"};
    map.combos[0][0].mask = (1u << 2) | (1u << 5);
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
    LocalInput local;
    auto read = [&] { return read_window_input(queue); };
    CHECK(read() == 0);
    const auto set = [&](SDL_GamepadButton button, bool down) {
        REQUIRE(SDL_SetJoystickVirtualButton(pad, button, down));
        poll();
    };
    SUBCASE("network wait cannot merge released buttons, direction, combo, start or coin") {
        set(SDL_GAMEPAD_BUTTON_SOUTH, true);
        CHECK(local.sample(0, false, read) == maple::kA);
        set(SDL_GAMEPAD_BUTTON_SOUTH, false);
        // The window keeps polling while Gekko retries the same local frame.
        for (auto button : {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST,
                            SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
                            SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_BACK}) {
            set(button, true);
            CHECK(read() != 0);
            CHECK(local.sample(0, false, read) == maple::kA);
            set(button, false);
        }
        CHECK(local.sample(1, false, read) == 0);
        set(SDL_GAMEPAD_BUTTON_DPAD_LEFT, true);
        set(SDL_GAMEPAD_BUTTON_DPAD_LEFT, false);
        set(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true);
        set(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true);
        CHECK(local.sample(1, false, read) == 0);
        const auto held = maple::kRight | maple::kC | maple::kZ;
        CHECK(local.sample(2, false, read) == held);
        CHECK(local.sample(3, false, read) == held);
        set(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, false);
        set(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, false);
        set(SDL_GAMEPAD_BUTTON_START, true);
        set(SDL_GAMEPAD_BUTTON_BACK, true);
        CHECK(local.sample(4, false, read) == (coin | maple::kStart));
    }
    SUBCASE("SOCD sees both directions before resolving the latest one") {
        set(SDL_GAMEPAD_BUTTON_DPAD_LEFT, true);
        CHECK(local.sample(0, false, read) == maple::kLeft);
        set(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true);
        CHECK(read() == (maple::kLeft | maple::kRight));
        CHECK(local.sample(1, false, read) == maple::kRight);
        set(SDL_GAMEPAD_BUTTON_BACK, true);
    }
    REQUIRE(SDL_DetachVirtualJoystick(id));
    poll();
    CHECK(read() == 0);
}

}  // namespace
}  // namespace dream::netplay
