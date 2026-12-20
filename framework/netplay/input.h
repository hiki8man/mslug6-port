#pragma once

#include <cstdint>
#include <stdexcept>

#include "boot/boot_socd.h"
#include "netplay/machine.h"

namespace dream::netplay {

// One owner per local seat. Host controls and SOCD history live outside
// guest snapshots. Replays and predictions already contain resolved inputs.
class LocalInput {
public:
    template <typename Read>
    std::uint32_t sample(int frame, bool recorded, Read read) {
        if (frame < 0 || frame < last_)
            throw std::logic_error("cannot resample past input");
        if (frame != last_) {
            auto keys = read();
            if (!recorded)
                keys = (keys & coin) | cleaner_.clean_held(static_cast<std::uint16_t>(keys));
            cached_ = keys;
            last_ = frame;
        }
        return cached_;
    }

private:
    boot::SocdCleaner cleaner_;
    int last_ = -1;
    std::uint32_t cached_ = 0;
};

}  // namespace dream::netplay
