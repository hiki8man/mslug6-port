#pragma once

#include <memory>
#include <string_view>
#include <vector>

#include "dream/render/input.h"

#include "input/device.h"

struct SDL_Gamepad;

namespace dream::input {

// Owned by the window thread. The UI gets a copy of devices(), never SDL handles.
class DeviceManager {
public:
    DeviceManager();
    ~DeviceManager();
    DeviceManager(const DeviceManager&) = delete;
    DeviceManager& operator=(const DeviceManager&) = delete;

    // Refresh once after a batch of hotplug/remapping events. The host pumps SDL
    // events before calling update() to take one shared snapshot for both players.
    void refresh();
    void update();
    void clear();
    const std::vector<DeviceInfo>& devices() const { return devices_; }
    bool down(std::string_view key, const render::Binding& binding) const;
    static std::string_view canonical_button(std::string_view code);
    std::vector<render::Binding> held(std::string_view key) const;
    SDL_Gamepad* gamepad(std::string_view key) const;

private:
    struct Device;
    const Device* find(std::string_view key) const;
    std::vector<std::unique_ptr<Device>> active_;
    std::vector<DeviceInfo> devices_;
};

}  // namespace dream::input
