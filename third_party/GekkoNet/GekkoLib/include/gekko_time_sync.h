#pragma once

namespace Gekko {

// Host deadlines and simulation frames are different clocks. A waiting poll
// consumes a deadline, while a catch-up batch can produce two forward frames.
// Keep this clock with the host's session driver, outside rollback snapshots.
class TimeSyncClock {
public:
    static constexpr unsigned DefaultMaxUs = 2000;
    static constexpr unsigned MaxUs = 4000;

    static double DelayUs(float ahead, unsigned max_us) noexcept {
        if (!(ahead > 0.35f && ahead < 64.f)) return 0.0;
        const double requested = (static_cast<double>(ahead) - 0.35) * 1000.0;
        const double delay = requested < max_us ? requested : max_us;
        return delay > 10.0 ? delay : 0.0;
    }

    void Reset() noexcept {
        cooldown_ = 30;
        pending_us_ = 0.0;
    }

    // Replace, never accumulate. Zero also invalidates a superseded notice.
    void Publish(double extra_us) noexcept { pending_us_ = extra_us; }

    double Tick(bool eligible) noexcept {
        if (cooldown_) --cooldown_;
        const double delay = pending_us_;
        pending_us_ = 0.0;
        return eligible && !cooldown_ ? delay : 0.0;
    }

private:
    unsigned cooldown_{};
    double pending_us_{};
};

} // namespace Gekko
