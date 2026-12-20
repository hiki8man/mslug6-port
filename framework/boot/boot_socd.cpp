#include "boot/boot_socd.h"

namespace dream::boot {

std::uint16_t SocdCleaner::clean_held(std::uint16_t held) noexcept {
    constexpr std::uint16_t kLr = dream::maple::kLeft | dream::maple::kRight;
    constexpr std::uint16_t kUd = dream::maple::kUp | dream::maple::kDown;

    const std::uint16_t cur = held;

    switch (mode_) {
        case SocdMode::Gsc2007: {
            // Opposite directions on the same frame cancel the one already held; the pair never
            // coexists, and the first frame of a switch reads neutral so a fast roll cannot
            // reverse in one frame.
            if ((cur & kLr) == kLr)
                held &= static_cast<std::uint16_t>(~prev_lr_);
            else if (cur & kLr)
                prev_lr_ = static_cast<std::uint16_t>(cur & kLr);

            if ((cur & kUd) == kUd)
                held &= static_cast<std::uint16_t>(~prev_ud_);
            else if (cur & kUd)
                prev_ud_ = static_cast<std::uint16_t>(cur & kUd);

            if (((held | previous_) & kLr) == kLr)
                held &= static_cast<std::uint16_t>(~kLr);
            if (((held | previous_) & kUd) == kUd)
                held &= static_cast<std::uint16_t>(~kUd);

            previous_ = held;
            break;
        }
        case SocdMode::Neutral: {
            if ((cur & kLr) == kLr)
                held &= static_cast<std::uint16_t>(~kLr);
            if ((cur & kUd) == kUd)
                held &= static_cast<std::uint16_t>(~kUd);
            previous_ = held;
            break;
        }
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
            previous_ = held;
            break;
        }
        case SocdMode::UpPriority: {
            if ((cur & kLr) == kLr)
                held &= static_cast<std::uint16_t>(~kLr);
            if ((cur & kUd) == kUd)
                held &= static_cast<std::uint16_t>(~dream::maple::kDown);
            previous_ = held;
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
