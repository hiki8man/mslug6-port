#include "boot/boot_socd.h"

namespace dream::boot {

std::uint16_t SocdCleaner::clean_held(std::uint16_t held) noexcept {
    constexpr std::uint16_t kLr = dream::maple::kLeft | dream::maple::kRight;
    constexpr std::uint16_t kUd = dream::maple::kUp | dream::maple::kDown;

    const std::uint16_t cur = held;

    switch (mode_) {
        case SocdMode::Neutral: {
            if ((cur & kLr) == kLr)
                held &= static_cast<std::uint16_t>(~kLr);
            if ((cur & kUd) == kUd)
                held &= static_cast<std::uint16_t>(~kUd);
            break;
        }
        case SocdMode::Gsc2007Rev4:
        case SocdMode::LastInput: {
            // Remember the older direction while both remain down. If both
            // first appear in one sample, there is no winner until one lifts.
            const auto resolve = [&held](std::uint16_t axis, std::uint16_t& older) {
                const auto pressed = static_cast<std::uint16_t>(held & axis);
                if (pressed == axis)
                    held &= static_cast<std::uint16_t>(~(older ? older : axis));
                else
                    older = pressed;
            };
            resolve(kLr, prev_lr_);
            resolve(kUd, prev_ud_);
            if (mode_ == SocdMode::LastInput)
                break;

            // A clean reversal is immediate. On a diagonal roll, keep only the shared
            // direction for one sample. Evaluate both axes against the same candidate.
            const auto candidate = held & (kLr | kUd);
            const bool shared = (previous_ & candidate) != 0;
            const auto transition = [&](std::uint16_t axis) {
                const bool reversed = ((previous_ | candidate) & axis) == axis;
                const bool overlap = (cur & axis) == axis;
                if (reversed && (overlap || shared))
                    held &= static_cast<std::uint16_t>(~axis);
            };
            transition(kLr);
            transition(kUd);
            previous_ = static_cast<std::uint16_t>(held & (kLr | kUd));
            break;
        }
        case SocdMode::UpPriority: {
            if ((cur & kLr) == kLr)
                held &= static_cast<std::uint16_t>(~kLr);
            if ((cur & kUd) == kUd)
                held &= static_cast<std::uint16_t>(~dream::maple::kDown);
            break;
        }
    }

    return held;
}

void SocdCleaner::clean(dream::maple::ControllerState& pad) noexcept {
    const auto held = clean_held(static_cast<std::uint16_t>(~pad.buttons));
    pad.buttons = static_cast<std::uint16_t>(0xFFFFu & ~held);
}

}  // namespace dream::boot
