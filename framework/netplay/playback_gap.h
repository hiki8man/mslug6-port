#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>
#include <vector>

#include "dream/runtime/aica/mixer.h"
#include "dream/runtime/checkpoint.h"
#include "dream/runtime/mem/dc_memory.h"

namespace dream::netplay {

// The output thread may run out of confirmed commands before the next
// device callback. Continue the current notes from a temporary branch, so
// every confirmed packet still starts at its original AICA sample position.
class PlaybackGap final : private mem::WriteWatch {
public:
    using Registers = std::array<std::uint8_t, 0x8000>;
    static constexpr unsigned overlap = 192;  // 4.35 ms at 44.1 kHz.

    PlaybackGap(aica::Mixer& mixer, Registers& regs, std::uint8_t* wave)
        : mixer_(mixer), regs_(regs), wave_(wave) {
        ranges[static_cast<unsigned>(mem::Bank::Aram)] = {wave_, mem::DcMemory::kAramSize,
                                                          seen_.data()};
    }
    PlaybackGap(const PlaybackGap&) = delete;
    PlaybackGap& operator=(const PlaybackGap&) = delete;

    template <class Render>
    void extend(Render render) {
        if (!saved_) {
            // The same mixer and register storage live through the wait.
            // Its original restore bindings remain valid.
            saved_.emplace(Checkpoint::Image{}, sizeof(Registers) + 16384);
            saved_->keep(regs_);
            mixer_.capture(*saved_);
            seen_.fill(0);
        }
        Track track(this);
        render();
    }

    void resume() {
        if (!saved_)
            return;
        // Continue the outgoing waveform briefly for a click-free handoff.
        // No samples from this lookahead get added to the device queue.
        {
            Track track(this);
            for (auto& s : tail_) mixer_.sample(s.left, s.right);
        }
        for (const auto& b : undo_) std::memcpy(wave_ + b.offset, b.data.data(), block);
        undo_.clear();
        saved_->restore();
        saved_.reset();
        remaining_ = overlap;
    }

    void blend(std::int16_t& left, std::int16_t& right) {
        if (!remaining_)
            return;
        const auto& s = tail_[overlap - remaining_];
        const int n = static_cast<int>(remaining_--);
        constexpr int total = overlap;
        left = static_cast<std::int16_t>((s.left * n + left * (total - n)) / total);
        right = static_cast<std::int16_t>((s.right * n + right * (total - n)) / total);
    }

private:
    // WriteWatch is thread-local. Watch only the playback copy of ARAM and
    // back up only the DSP delay blocks actually written during this gap.
    struct Track {
        WriteWatch* previous;
        explicit Track(WriteWatch* watch) : previous(std::exchange(active, watch)) {}
        ~Track() { active = previous; }
    };
    struct Block {
        unsigned offset;
        std::array<std::uint8_t, block> data;
    };
    void capture(mem::Bank, unsigned index) override {
        auto& b = undo_.emplace_back();
        b.offset = index * block;
        std::memcpy(b.data.data(), wave_ + b.offset, block);
    }
    struct Stereo {
        std::int16_t left, right;
    };
    aica::Mixer& mixer_;
    Registers& regs_;
    std::uint8_t* wave_;
    std::optional<Checkpoint> saved_;
    std::array<std::uint64_t, mem::DcMemory::kAramSize / block / 64> seen_{};
    std::vector<Block> undo_;
    std::array<Stereo, overlap> tail_{};
    unsigned remaining_ = 0;
};
}  // namespace dream::netplay
