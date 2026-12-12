// SDL virtual devices only. No window, controller hardware or game data required.
#include <cstdio>

#include "input/device_manager.h"

#include <SDL3/SDL.h>

namespace {

using dream::input::DeviceInfo;
using dream::input::DeviceManager;
using dream::render::Binding;
using dream::render::BindSource;

#define CHECK_INPUT(expr)                                                                       \
    do {                                                                                        \
        if (!(expr)) {                                                                          \
            std::fprintf(stderr, "line %d: %s failed (%s)\n", __LINE__, #expr, SDL_GetError()); \
            return false;                                                                       \
        }                                                                                       \
    } while (false)

SDL_JoystickID attach(bool raw) {
    SDL_VirtualJoystickDesc desc{};
    SDL_INIT_INTERFACE(&desc);
    desc.type =
        static_cast<Uint16>(raw ? SDL_JOYSTICK_TYPE_ARCADE_STICK : SDL_JOYSTICK_TYPE_GAMEPAD);
    desc.name = raw ? "Virtual arcade stick" : "Virtual twin pads";
    desc.vendor_id = 0xaaa3;
    desc.product_id = raw ? 0x2203 : 0x2201;
    desc.nbuttons = 15;
    desc.naxes = 6;
    desc.nhats = 1;
    return SDL_AttachVirtualJoystick(&desc);
}

DeviceInfo lookup(const DeviceManager& manager, SDL_JoystickID id) {
    for (const auto& info : manager.devices())
        if (info.instance == id)
            return info;
    return {};
}

bool exercise() {
    DeviceManager manager;
    const auto first = attach(false);
    const auto second = attach(false);
    const auto raw = attach(true);
    CHECK_INPUT(first && second && raw);
    manager.refresh();
    const auto a = lookup(manager, first);
    const auto b = lookup(manager, second);
    const auto stick = lookup(manager, raw);
    CHECK_INPUT(!a.key.empty() && !b.key.empty() && !stick.key.empty());
    CHECK_INPUT(a.key != b.key && a.name != b.name);
    CHECK_INPUT(!a.raw && !b.raw && stick.raw);
    CHECK_INPUT(manager.gamepad(a.key) && manager.gamepad(b.key) && !manager.gamepad(stick.key));
    CHECK_INPUT(a.labels.contains("a") && a.labels.at("a") == a.labels.at("south"));

    auto* p2 = SDL_GetJoystickFromID(second);
    auto* joystick = SDL_GetJoystickFromID(raw);
    CHECK_INPUT(p2 && joystick);
    const auto update = [&] {
        SDL_PumpEvents();
        manager.update();
    };
    CHECK_INPUT(SDL_SetJoystickVirtualButton(p2, 0, true));
    CHECK_INPUT(SDL_SetJoystickVirtualButton(joystick, 4, true));
    CHECK_INPUT(SDL_SetJoystickVirtualHat(joystick, 0, SDL_HAT_RIGHTUP));
    CHECK_INPUT(SDL_SetJoystickVirtualAxis(joystick, 0, -23000));
    update();
    const Binding button{BindSource::Button, "a"};
    CHECK_INPUT(!manager.down(a.key, button) && manager.down(b.key, button));
    CHECK_INPUT(manager.down(b.key, {BindSource::Button, "south"}));
    CHECK_INPUT(!manager.down(b.key, {BindSource::Button, "raw_b0"}));
    CHECK_INPUT(manager.down(stick.key, {BindSource::Button, "raw_b4"}));
    CHECK_INPUT(manager.down(stick.key, {BindSource::Button, "raw_h0_up"}));
    CHECK_INPUT(manager.down(stick.key, {BindSource::Button, "raw_h0_right"}));
    CHECK_INPUT(!manager.down(stick.key, {BindSource::Button, "raw_h0_left"}));
    CHECK_INPUT(manager.down(stick.key, {BindSource::Axis, "raw_a0", -1}));
    CHECK_INPUT(manager.held(stick.key).size() == 4);

    // SDL virtual trigger inputs cover the full signed joystick range. After
    // mapping they are positive only, with the centre near 16384.
    const Binding stick_x{BindSource::Axis, "leftx", 1};
    const Binding lt{BindSource::Axis, "lefttrigger", 1};
    const auto move = [&](Sint16 x, Sint16 trigger) {
        if (!SDL_SetJoystickVirtualAxis(p2, 0, x) || !SDL_SetJoystickVirtualAxis(p2, 4, trigger))
            return false;
        update();
        return true;
    };
    CHECK_INPUT(move(13000, -20000) && !manager.down(b.key, stick_x) && !manager.down(b.key, lt));
    CHECK_INPUT(move(18000, -14000) && manager.down(b.key, stick_x) && manager.down(b.key, lt));
    CHECK_INPUT(move(13000, -20000) && manager.down(b.key, stick_x) && manager.down(b.key, lt));
    CHECK_INPUT(SDL_DetachVirtualJoystick(first));
    manager.refresh();
    update();
    CHECK_INPUT(lookup(manager, second).key == b.key && !manager.gamepad(a.key));
    CHECK_INPUT(manager.down(b.key, button) && manager.down(b.key, stick_x) &&
                manager.down(b.key, lt));
    CHECK_INPUT(move(11000, -24000) && !manager.down(b.key, stick_x) && !manager.down(b.key, lt));
    CHECK_INPUT(move(-20000, -32768) && manager.down(b.key, {BindSource::Axis, "leftx", -1}));

    const auto replugged = attach(false);
    CHECK_INPUT(replugged && replugged != first);
    manager.refresh();
    update();
    CHECK_INPUT(lookup(manager, replugged).key == a.key && lookup(manager, second).key == b.key);
    CHECK_INPUT(!manager.down(a.key, button) && manager.down(b.key, button));
    CHECK_INPUT(SDL_DetachVirtualJoystick(raw) && SDL_DetachVirtualJoystick(second) &&
                SDL_DetachVirtualJoystick(replugged));
    manager.refresh();
    CHECK_INPUT(manager.held(stick.key).empty() && !manager.down(b.key, button));
    manager.clear();
    CHECK_INPUT(manager.devices().empty());
    return true;
}

}  // namespace

int main() {
    if (!SDL_Init(SDL_INIT_GAMEPAD)) {
        std::fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    const bool ok = exercise();
    SDL_Quit();
    return ok ? 0 : 1;
}
