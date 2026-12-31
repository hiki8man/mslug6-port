#pragma once

#include <cstdint>

#include "dream/runtime/maple/maple.h"

namespace dream::boot {

enum class SocdMode : std::uint8_t {
    // GSC2007 Rev.4: pause a reversing axis for one sample on overlap or a shared diagonal.
    Gsc2007Rev4,
    Gsc2007 = Gsc2007Rev4,  // Existing callers select the updated rule.
    // Standard arcade neutral: Left+Right -> neutral, Up+Down -> neutral.
    Neutral,
    // Pure last-input-priority without a neutral transition frame.
    LastInput,
    // Classic Hitbox: Left+Right -> neutral, Up+Down -> Up.
    UpPriority,
};

// Stateful per-player SOCD (Simultaneous Opposite Cardinal Directions) cleaner.
// Each player must own an independent instance so P1 and P2 never cross-contaminate state.
class SocdCleaner {
public:
    explicit SocdCleaner(SocdMode mode = SocdMode::LastInput) noexcept : mode_(mode) {}

    void set_mode(SocdMode mode) noexcept {
        if (mode_ != mode) {
            reset();
            mode_ = mode;
        }
    }
    SocdMode mode() const noexcept { return mode_; }

    void reset() noexcept {
        prev_lr_ = 0;
        prev_ud_ = 0;
        previous_ = 0;
    }

    // Cleans an active-high Maple button mask (kUp/kDown/kLeft/kRight bits).
    std::uint16_t clean_held(std::uint16_t held) noexcept;

    // Cleans an active-low Maple ControllerState in place.
    void clean(dream::maple::ControllerState& pad) noexcept;

private:
    SocdMode mode_;
    std::uint16_t prev_lr_ = 0;
    std::uint16_t prev_ud_ = 0;
    std::uint16_t previous_ = 0;
};

}  // namespace dream::boot
