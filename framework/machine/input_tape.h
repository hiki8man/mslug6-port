#pragma once

#include <cstdint>
#include <cstdio>
#include <span>
#include <utility>
#include <vector>

#include "dream/runtime/maple/maple.h"

namespace dream::boot {

// Old rows apply at VBlank Out. Within that interval each M row consumes one
// valid controller list, even if both ports were queried. Never count DMA replies.
struct InputTape {
    using Pad = maple::ControllerState;
    using Row = std::pair<std::uint64_t, Pad>;

    std::vector<bool> at_read;
    std::FILE* output = nullptr;
    std::uint64_t frame = 0;
    std::size_t unchanged = 0;
    bool scripted = false;
    bool coin = false;

    InputTape() = default;
    InputTape(const InputTape&) = delete;
    InputTape& operator=(const InputTape&) = delete;
    ~InputTape() { close(); }
    void close() {
        if (output)
            std::fclose(std::exchange(output, nullptr));
    }

    void begin(std::uint64_t f, std::span<const Row> rows, std::size_t& next, Pad& pad) {
        frame = f;
        unchanged = 0;
        while (next < rows.size()) {
            const auto& [when, state] = rows[next];
            if (when > f || (when == f && at_read[next]))
                break;
            pad = state;
            ++next;
        }
    }

    void read(std::span<const Row> rows, std::size_t& next, Pad& pad,
              bool keep_buttons = false) const {
        if (next < rows.size() && rows[next].first == frame && at_read[next]) {
            // --press owns the digital buttons for the entire interval.
            const auto buttons = pad.buttons;
            pad = rows[next++].second;
            if (keep_buttons)
                pad.buttons = buttons;
        }
    }

    // Defer unchanged lists. Only a subsequent change in the same interval
    // requires placeholders. The saved pad and row cursor suffice for replay.
    template <class Write>
    void record(Pad pad, bool list, Pad& last, std::uint64_t& count, Write write) {
        if (coin)
            pad.buttons &= static_cast<std::uint16_t>(~maple::kD);
        if (count && pad.buttons == last.buttons && pad.rtrigger == last.rtrigger &&
            pad.ltrigger == last.ltrigger && pad.joy_x == last.joy_x && pad.joy_y == last.joy_y &&
            pad.joy2_x == last.joy2_x && pad.joy2_y == last.joy2_y) {
            if (list)
                ++unchanged;
            return;
        }
        while (unchanged) {
            write(frame, last, true);
            --unchanged;
            ++count;
        }
        write(frame, pad, list);
        last = pad;
        ++count;
    }
};

}  // namespace dream::boot
