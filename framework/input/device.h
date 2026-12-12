#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace dream::input {

// A handle-free snapshot that can be safely copied to the UI thread.
struct DeviceInfo {
    std::string key;
    std::string name;
    std::uint32_t instance = 0;
    bool raw = false;
    std::map<std::string, std::string> labels;
};

}  // namespace dream::input
