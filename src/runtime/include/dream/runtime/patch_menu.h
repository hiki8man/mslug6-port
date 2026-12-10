#pragma once

namespace dream {

// The overlay stores these descriptors for one run. Their text is owned by the game profile.
struct PatchMenuEntry {
    const char* key;
    const char* label;
    const char* description;
    bool enabled_by_default;
    bool live = false;
};

}  // namespace dream
