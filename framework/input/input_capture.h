#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "dream/render/input.h"

namespace dream::input {

class DeviceManager;

class InputCapture {
public:
    void begin(const DeviceManager& manager, const std::string& key);
    void cancel();
    void key_down(const char* name);
    void poll(const DeviceManager& manager);
    bool active() const { return active_; }
    bool take(render::Binding& out, bool& cancelled);

private:
    void finish(render::Binding b);
    std::vector<render::Binding> previous_;
    std::string device_;
    std::uint32_t instance_ = 0;
    bool active_ = false;
    bool ready_ = false;
    render::Binding result_;
};

}  // namespace dream::input
