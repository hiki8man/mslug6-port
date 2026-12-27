#include "input/device_manager.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>

#include "dream/log.h"

#include <SDL3/SDL.h>

namespace dream::input {
namespace {

using render::Binding;
using render::BindSource;

// Instance IDs last only for a connection. Persist a deterministic fingerprint,
// keeping the actual serial number and OS device path out of configuration files.
std::string fingerprint(SDL_Joystick* joystick) {
    char guid[33]{};
    SDL_GUIDToString(SDL_GetJoystickGUID(joystick), guid, sizeof(guid));
    std::uint64_t hash = 14695981039346656037ull;
    auto add = [&](const char* field) {
        if (field) {
            while (*field) {
                hash ^= static_cast<unsigned char>(*field++);
                hash *= 1099511628211ull;
            }
        }
        hash *= 1099511628211ull;
    };
    add(guid);
    if (const char* serial = SDL_GetJoystickSerial(joystick); serial && *serial) {
        add("serial");
        add(serial);
    } else {
        add("name");
        add(SDL_GetJoystickName(joystick));
        add(SDL_GetJoystickPath(joystick));
    }
    std::string key(16, '0');
    for (auto it = key.rbegin(); it != key.rend(); ++it) {
        *it = "0123456789abcdef"[hash & 15u];
        hash >>= 4;
    }
    return key;
}

constexpr std::array kNames = {"a", "b", "x", "y"};
constexpr std::array kPositions = {"south", "east", "west", "north"};

void button_labels(DeviceInfo& info, SDL_Gamepad* pad) {
    constexpr std::array labels = {"", "A", "B", "X", "Y", "×", "○", "□", "△"};
    for (std::size_t i = 0; i < kPositions.size(); ++i) {
        const auto label = SDL_GetGamepadButtonLabel(pad, static_cast<SDL_GamepadButton>(i));
        if (label > SDL_GAMEPAD_BUTTON_LABEL_UNKNOWN &&
            static_cast<std::size_t>(label) < labels.size()) {
            info.labels[kNames[i]] = labels[label];
            info.labels[kPositions[i]] = labels[label];
        }
    }
    const auto type = SDL_GetGamepadType(pad);
    const bool ps = type == SDL_GAMEPAD_TYPE_PS3 || type == SDL_GAMEPAD_TYPE_PS4 ||
                    type == SDL_GAMEPAD_TYPE_PS5;
    const bool sw = type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO ||
                    type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR ||
                    type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT ||
                    type == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT;
    auto& names = info.labels;
    names["leftshoulder"] = ps ? "L1" : sw ? "L" : "LB";
    names["rightshoulder"] = ps ? "R1" : sw ? "R" : "RB";
    names["lefttrigger"] = ps ? "L2" : sw ? "ZL" : "LT";
    names["righttrigger"] = ps ? "R2" : sw ? "ZR" : "RT";
    names["guide"] = ps ? "PS" : sw ? "Home" : "Guide";
    names["start"] = "Start";
    names["back"] = "Back";
    if (type == SDL_GAMEPAD_TYPE_PS4 || type == SDL_GAMEPAD_TYPE_PS5) {
        names["start"] = "Options";
        names["back"] = type == SDL_GAMEPAD_TYPE_PS5 ? "Create" : "Share";
    } else if (type == SDL_GAMEPAD_TYPE_PS3) {
        names["back"] = "Select";
    } else if (type == SDL_GAMEPAD_TYPE_XBOXONE) {
        names["start"] = "Menu";
        names["back"] = "View";
    } else if (sw) {
        names["start"] = "+";
        names["back"] = "-";
    }
}

// Digital hysteresis for sticks (50% / 35%) and triggers (25% / 15%).
int digital_axis(int previous, int value, bool trigger) {
    const int press = trigger ? 8192 : 16384;
    const int release = trigger ? 4915 : 11468;
    if (value >= press)
        return 1;
    if (!trigger && value <= -press)
        return -1;
    return previous * value > release ? previous : 0;
}

}  // namespace

struct DeviceManager::Device {
    SDL_Gamepad* pad = nullptr;
    SDL_Joystick* joystick = nullptr;
    DeviceInfo info;
    std::vector<int> axes;
    std::vector<Binding> pressed;
    int buttons = 0, hats = 0;

    ~Device() {
        // SDL_GetGamepadJoystick borrows the gamepad's reference.
        if (pad)
            SDL_CloseGamepad(pad);
        else if (joystick)
            SDL_CloseJoystick(joystick);
    }

    bool open(SDL_JoystickID id) {
        info.instance = id;
        info.raw = !SDL_IsGamepad(id);
        if (info.raw) {
            joystick = SDL_OpenJoystick(id);
        } else {
            pad = SDL_OpenGamepad(id);
            if (pad)
                joystick = SDL_GetGamepadJoystick(pad);
        }
        if (!joystick)
            return false;
        const char* name = pad ? SDL_GetGamepadName(pad) : SDL_GetJoystickName(joystick);
        info.name = name && *name ? name : pad ? "Gamepad" : "Joystick";
        if (pad) {
            axes.resize(SDL_GAMEPAD_AXIS_COUNT);
            buttons = SDL_GAMEPAD_BUTTON_COUNT;
        } else {
            axes.resize(std::max(0, SDL_GetNumJoystickAxes(joystick)));
            buttons = SDL_GetNumJoystickButtons(joystick);
            hats = SDL_GetNumJoystickHats(joystick);
        }
        return true;
    }

    void sample() {
        pressed.clear();
        if (!SDL_JoystickConnected(joystick)) {
            std::fill(axes.begin(), axes.end(), 0);
            return;
        }
        for (int i = 0; i < buttons; ++i) {
            if (pad) {
                const auto button = static_cast<SDL_GamepadButton>(i);
                if (SDL_GetGamepadButton(pad, button))
                    pressed.push_back({BindSource::Button, SDL_GetGamepadStringForButton(button)});
            } else if (SDL_GetJoystickButton(joystick, i)) {
                pressed.push_back({BindSource::Button, "raw_b" + std::to_string(i)});
            }
        }
        for (int i = 0; i < hats; ++i) {
            const auto hat = SDL_GetJoystickHat(joystick, i);
            constexpr std::array directions = {"up", "right", "down", "left"};
            // Diagonals assert both cardinal controls.
            for (unsigned d = 0; d < directions.size(); ++d)
                if (hat & (1u << d))
                    pressed.push_back(
                        {BindSource::Button, "raw_h" + std::to_string(i) + "_" + directions[d]});
        }
        for (std::size_t i = 0; i < axes.size(); ++i) {
            const auto axis = pad ? static_cast<SDL_GamepadAxis>(i) : SDL_GAMEPAD_AXIS_INVALID;
            const int value = pad ? SDL_GetGamepadAxis(pad, axis)
                                  : SDL_GetJoystickAxis(joystick, static_cast<int>(i));
            axes[i] = digital_axis(axes[i], value, pad && axis >= SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
            if (axes[i])
                pressed.push_back(
                    {BindSource::Axis,
                     pad ? SDL_GetGamepadStringForAxis(axis) : "raw_a" + std::to_string(i),
                     axes[i]});
        }
    }
};

DeviceManager::DeviceManager() = default;
DeviceManager::~DeviceManager() = default;

void DeviceManager::refresh() {
    int count = 0;
    std::unique_ptr<SDL_JoystickID, decltype(&SDL_free)> ids(SDL_GetJoysticks(&count), SDL_free);
    if (!ids)
        return;
    const auto end = ids.get() + count;
    // Remove departed devices before allocating keys for arrivals. Leave each
    // surviving handle, key and axis history untouched, even for identical pads.
    std::erase_if(active_, [&](const auto& d) {
        const auto id = d->info.instance;
        return std::find(ids.get(), end, id) == end || d->info.raw == SDL_IsGamepad(id);
    });
    for (int i = 0; i < count; ++i) {
        const auto id = ids.get()[i];
        if (std::any_of(active_.begin(), active_.end(),
                        [&](const auto& d) { return d->info.instance == id; }))
            continue;
        auto d = std::make_unique<Device>();
        if (!d->open(id)) {
            DREAM_LOG_WARN(Input, "Unable to open controller");
            continue;
        }
        const auto base = fingerprint(d->joystick);
        d->info.key = base;
        for (unsigned n = 2; find(d->info.key); ++n) d->info.key = base + "_" + std::to_string(n);
        const auto name = d->info.name;
        for (unsigned n = 2;
             std::any_of(active_.begin(), active_.end(),
                         [&](const auto& other) { return other->info.name == d->info.name; });
             ++n)
            d->info.name = name + " #" + std::to_string(n);
        active_.push_back(std::move(d));
    }
    devices_.clear();
    for (const auto& d : active_) {
        if (d->pad)
            button_labels(d->info, d->pad);
        devices_.push_back(d->info);
    }
    DREAM_LOG_INFO(Input, "Controllers available=%zu", devices_.size());
}

void DeviceManager::update() {
    for (const auto& d : active_) d->sample();
}

void DeviceManager::clear() {
    active_.clear();
    devices_.clear();
}

const DeviceManager::Device* DeviceManager::find(std::string_view key) const {
    for (const auto& d : active_)
        if (d->info.key == key)
            return d.get();
    return nullptr;
}

std::string_view DeviceManager::canonical_button(std::string_view code) {
    for (std::size_t i = 0; i < kPositions.size(); ++i)
        if (code == kPositions[i])
            return kNames[i];
    return code;
}

bool DeviceManager::down(std::string_view key, const Binding& binding) const {
    const auto* d = find(key);
    if (!d)
        return false;
    const auto code = canonical_button(binding.code);
    return std::any_of(d->pressed.begin(), d->pressed.end(), [&](const Binding& held) {
        return held.source == binding.source && held.code == code &&
               (held.source != BindSource::Axis || held.sign == binding.sign);
    });
}

std::vector<Binding> DeviceManager::held(std::string_view key) const {
    const auto* d = find(key);
    return d ? d->pressed : std::vector<Binding>{};
}

SDL_Gamepad* DeviceManager::gamepad(std::string_view key) const {
    const auto* d = find(key);
    return d ? d->pad : nullptr;
}

}  // namespace dream::input
