#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace dream {

// Host preferences, independent of the guest's sound registers and saved state.
struct AudioLevels {
    int master = 100;
    int music = 100;
    int effects = 100;
    int voice = 100;
    bool operator==(const AudioLevels&) const = default;
};

enum class AudioMenu { Hidden, Master, Groups };

enum class AudioGroup { Effects, Music, Voice };

// Classify sound RAM start addresses, since the driver reuses AICA slots.
// Zero is an unused entry. Unclassified samples follow the effects control.
struct AudioSources {
    std::array<std::uint32_t, 2> music{};
    std::array<std::uint32_t, 32> voices{};

    bool operator==(const AudioSources&) const = default;

    AudioGroup group_for(std::uint32_t address) const noexcept {
        if (address) {
            if (address == music[0] || address == music[1])
                return AudioGroup::Music;
            if (std::find(voices.begin(), voices.end(), address) != voices.end())
                return AudioGroup::Voice;
        }
        return AudioGroup::Effects;
    }
};

}  // namespace dream
