#include "input/input_capture.h"

#include <algorithm>
#include <utility>

#include "input/device_manager.h"

namespace dream::input {

void InputCapture::begin(const DeviceManager& manager, const std::string& key) {
    active_ = true;
    ready_ = false;
    device_ = key;
    instance_ = 0;
    previous_ = manager.held(key);
    for (const auto& d : manager.devices())
        if (d.key == key)
            instance_ = d.instance;
}

void InputCapture::cancel() {
    active_ = ready_ = false;
    previous_.clear();
}

void InputCapture::finish(render::Binding b) {
    active_ = false;
    ready_ = true;
    result_ = std::move(b);
}

void InputCapture::key_down(const char* name) {
    if (!active_)
        return;
    if (!name)
        finish({});
    else if (device_.empty() && *name)
        finish({render::BindSource::Key, name});
}

void InputCapture::poll(const DeviceManager& manager) {
    if (!active_ || device_.empty())
        return;
    for (const auto& d : manager.devices()) {
        if (d.key != device_ || d.instance != instance_)
            continue;
        auto held = manager.held(device_);
        for (const auto& b : held) {
            if (std::find(previous_.begin(), previous_.end(), b) == previous_.end()) {
                finish(b);
                return;
            }
        }
        previous_ = std::move(held);
        return;
    }
    finish({});  // Lost device, including a rapid unplug/replug with a new instance ID.
}

bool InputCapture::take(render::Binding& out, bool& cancelled) {
    if (!ready_)
        return false;
    ready_ = false;
    out = std::move(result_);
    cancelled = !out.bound();
    return true;
}

}  // namespace dream::input
