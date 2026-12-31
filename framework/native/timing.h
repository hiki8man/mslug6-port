#pragma once

#include <cstddef>
#include <cstdint>

#include "dream/runtime/sh4/ctx.h"

namespace dream::native::timing {

// Built from the same cycle charges as the fallback translation. Entries are
// counts in SH-4 cycles. An adapter must check the length and select the costs
// of the path it actually takes before making any guest-visible changes.
class Path {
public:
    template <typename... Costs>
    constexpr explicit Path(Costs... costs) noexcept
        : costs_{static_cast<std::uint32_t>(costs)...}, count_(sizeof...(costs)) {
        static_assert(sizeof...(costs) <= 16);
    }

    constexpr std::size_t size() const noexcept { return count_; }
    constexpr std::uint32_t operator[](std::size_t index) const noexcept { return costs_[index]; }
    constexpr std::uint64_t total() const noexcept {
        std::uint64_t n = 0;
        for (std::size_t i = 0; i < size(); ++i) n += costs_[i];
        return n;
    }

    // An event exactly on the last cycle must still see the original poll.
    // Subtract only after comparing so a near-wrap deadline cannot pass by accident.
    constexpr bool fits(const sh4::Ctx& c, std::uint64_t cycles) const noexcept {
        return size() && cycles && c.cycles < c.next_event && cycles < c.next_event - c.cycles;
    }
    constexpr bool fits(const sh4::Ctx& c) const noexcept { return fits(c, total()); }

private:
    std::uint32_t costs_[16];
    std::uint32_t count_;
};

}  // namespace dream::native::timing
