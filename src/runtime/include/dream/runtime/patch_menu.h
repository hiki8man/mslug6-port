#pragma once

#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace dream {

using PatchSettings = std::map<std::string, bool, std::less<>>;

// The overlay stores these descriptors for one run. Their text is owned by the game profile.
struct PatchMenuEntry {
    const char* key;
    const char* label;
    const char* description;
    bool enabled_by_default;
    bool live = false;
    std::span<const std::string_view> legacy_keys = {};

    std::optional<bool> configured_value(const PatchSettings& settings) const {
        if (const auto setting = settings.find(key); setting != settings.end())
            return setting->second;

        std::optional<bool> enabled;
        for (const auto legacy_key : legacy_keys) {
            if (const auto setting = settings.find(legacy_key); setting != settings.end()) {
                if (!setting->second)
                    return false;
                enabled = true;
            }
        }
        return enabled;
    }
};

}  // namespace dream
