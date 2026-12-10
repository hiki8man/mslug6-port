#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace dream {

enum class ArcadeSettingGroup { Game, System, Coin };

struct ArcadeSettingEntry {
    ArcadeSettingGroup group;
    const char* label;
    const char* timing;
    int first;
    int last;
    int step = 1;
    std::span<const char* const> choices = {};
    const char* format = nullptr;
};

struct ArcadeSettingChange {
    std::size_t index;
    int value;
    std::uint64_t revision;
};

struct ArcadeSettingState {
    int value = -1;
    std::uint64_t revision = 0;
    bool failed = false;

    bool operator==(const ArcadeSettingState&) const = default;
};

}  // namespace dream
