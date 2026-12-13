// Dreamcast real-time clock (in the AICA block at 0x00710000): a 32-bit count of seconds since
// 1950-01-01 00:00 read as two 16-bit halves, writable after the enable register is set, as in
// Flycast's aica_if.cpp (GPL-2.0, ADR 1). The owner can tick it on the guest clock or synchronize
// it to host local time.
#pragma once

#include <cstdint>
#include <optional>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/mem/dc_memory.h"

namespace dream::aica {

class Rtc final : public mem::MmioHandler {
public:
    static constexpr std::uint32_t kBase = 0x00710000u, kEnd = 0x00710100u;
    static constexpr std::uint32_t kSecondsHi = 0x0, kSecondsLo = 0x4, kEnable = 0x8;
    // Seconds between the Dreamcast epoch (1950-01-01) and the Unix epoch (1970-01-01).
    static constexpr std::uint32_t kUnixEpochOffset = (20u * 365u + 5u) * 24u * 60u * 60u;

    explicit Rtc(std::uint32_t seconds) noexcept : seconds_(seconds) {}

    void capture(Checkpoint& slot) {
        slot.keep(seconds_, enable_);
        const auto valid = slot.value(static_cast<std::uint8_t>(last_host_seconds_.has_value()));
        slot.require(valid <= 1);
        const auto seconds = slot.value(last_host_seconds_.value_or(0));
        slot.remember(last_host_seconds_, valid ? std::optional{seconds} : std::nullopt);
    }
    std::uint32_t seconds() const noexcept { return seconds_; }
    void tick() noexcept { ++seconds_; }

    void synchronize_host_time(std::uint32_t seconds) noexcept {
        // Keep both halves of a guest write together and allow a readback in the same host second.
        if (!enable_ && last_host_seconds_ != seconds) {
            seconds_ = seconds;
            last_host_seconds_ = seconds;
        }
    }

    std::uint32_t read(std::uint32_t addr, unsigned) override {
        switch (addr & 0xFFu) {
            case kSecondsHi:
                return (seconds_ >> 16) & 0xFFFFu;
            case kSecondsLo:
                return seconds_ & 0xFFFFu;
            case kEnable:
                return enable_;
            default:
                return 0;
        }
    }
    void write(std::uint32_t addr, std::uint32_t v, unsigned) override {
        switch (addr & 0xFFu) {
            case kSecondsHi:
                if (enable_) {
                    seconds_ = (seconds_ & 0xFFFFu) | ((v & 0xFFFFu) << 16);
                    enable_ = 0;  // the high half is the last write of a set; it re-locks
                }
                break;
            case kSecondsLo:
                if (enable_)
                    seconds_ = (seconds_ & 0xFFFF0000u) | (v & 0xFFFFu);
                break;
            case kEnable:
                enable_ = v & 1u;
                break;
            default:
                break;
        }
    }

private:
    std::uint32_t seconds_;
    std::uint32_t enable_ = 0;
    std::optional<std::uint32_t> last_host_seconds_;
};

}  // namespace dream::aica
