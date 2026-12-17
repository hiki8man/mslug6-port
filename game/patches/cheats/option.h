#pragma once

#include <algorithm>
#include <array>
#include <atomic>

#include "game/hooks/cheats.h"
#include "patches/patch.h"

namespace dream::mslug6::cheats {

// The menu thread publishes a selection even while the guest is paused. Hooks only read
// it at the original gameplay decisions. No addresses or inventory snapshots survive a load.
using Selection = std::atomic<int>;
using Players = std::array<Selection, 2>;

inline int selected(const Players& choices, unsigned player) noexcept {
    return player < choices.size() ? choices[player].load(std::memory_order_relaxed) : 0;
}

class Option final : public boot::Patch {
public:
    Option(Selection& selection, const char* key, const char* description, MenuOption option,
           bool separator = false)
        : Patch({key, key, description, option, true, {}, PatchPage::Cheats, separator}),
          selection_(selection) {}

    bool configure(int value, const boot::PatchOptions& options) override {
        available_ = options.game_id == "mslug6" && options.atomiswave;
        request_live_change(value);
        return available_ && value != 0;
    }

    void request_live_change(int value) override {
        selection_.store(available_ ? value : 0, std::memory_order_relaxed);
    }

private:
    Selection& selection_;
    bool available_ = false;
};

enum Supply { Original, OneAndHalf, Double, Triple, Unlimited };
inline constexpr std::array kSupplyLabels{"cheat.original", "cheat.1_5x", "cheat.2x", "cheat.3x",
                                          "cheat.unlimited"};
inline constexpr auto kSupply = MenuOption::choice(kSupplyLabels);
static_assert(kSupply.last == Unlimited);

inline std::uint32_t scaled_gain(int mode, std::uint32_t amount) noexcept {
    switch (mode) {
        case OneAndHalf:
            return (amount * 3 + 1) / 2;
        case Double:
            return amount * 2;
        case Triple:
            return amount * 3;
        default:
            return amount;
    }
}

}  // namespace dream::mslug6::cheats
