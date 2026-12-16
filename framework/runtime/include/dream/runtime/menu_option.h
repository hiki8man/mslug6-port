#pragma once

#include <cstdint>
#include <span>

namespace dream {

// Static menu metadata. Labels and format keys are owned by the profile.
// The value is 0/1 for Bool, a zero-based index for Choice, or the actual Number.
struct MenuOption {
    enum class Kind { Bool, Choice, Number };
    Kind kind;
    int first;
    int last;
    int step;
    int default_value;
    std::span<const char* const> labels = {};
    const char* format = nullptr;

    static constexpr MenuOption toggle(bool initial) { return {Kind::Bool, 0, 1, 1, initial}; }
    static constexpr MenuOption choice(std::span<const char* const> labels, int initial = 0) {
        return {Kind::Choice, 0, static_cast<int>(labels.size()) - 1, 1, initial, labels};
    }
    static constexpr MenuOption number(int first, int last, int step, int initial,
                                       const char* format = nullptr) {
        return {Kind::Number, first, last, step, initial, {}, format};
    }

    constexpr bool accepts(std::int64_t value) const {
        return step > 0 && value >= first && value <= last && (value - first) % step == 0;
    }
};

}  // namespace dream
