#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "dream/runtime/checkpoint.h"

namespace dream::aw {

// A checkpoint must restore the RAM the program sees, including task contexts in SRAM.
// Keep the pre-load battery image for shutdown and mirror subsequent hardware writes to
// both copies. Loading a slot alone can never roll back a later TEST setting on disk.
class NvramImage {
public:
    NvramImage(std::size_t size, std::uint8_t fill) : live_(size, fill) {}

    void capture(Checkpoint& slot) {
        // Allocate on save so the first restore only copies bytes.
        battery_.reserve(live_.size());
        slot.on_restore([this] {
            if (battery_.empty())
                battery_ = live_;
        });
        slot.bytes(live_.data(), live_.size());
    }

    void begin_boot() {
        if (!battery_.empty()) {
            live_.swap(battery_);
            battery_.clear();
        }
    }

    std::vector<std::uint8_t>& boot_image() { return live_; }
    const std::vector<std::uint8_t>& persistent() const {
        return battery_.empty() ? live_ : battery_;
    }
    std::uint8_t operator[](std::size_t offset) const { return live_[offset]; }

    void store(std::size_t offset, std::uint8_t value) {
        live_[offset] = value;
        if (!battery_.empty())
            battery_[offset] = value;
    }
    void program(std::size_t offset, std::uint8_t value) {
        live_[offset] &= value;
        if (!battery_.empty())
            battery_[offset] &= value;
    }
    void erase(std::size_t offset, std::size_t length) {
        std::fill_n(live_.data() + offset, length, std::uint8_t{0xff});
        if (!battery_.empty())
            std::fill_n(battery_.data() + offset, length, std::uint8_t{0xff});
    }

private:
    std::vector<std::uint8_t> live_, battery_;
};

}  // namespace dream::aw
