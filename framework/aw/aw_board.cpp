#include "aw/aw_board.h"

namespace dream::aw {

std::uint32_t Board::read(std::uint32_t addr, unsigned size) {
    const std::uint32_t off = (addr - kBase) & 0x7FFu;
    if (size == 4) {
        return (read(addr, 2) & 0xFFFFu) | (read(addr + 2, 2) << 16);
    }
    switch (off & ~3u) {
        case 0x280:
            // a/b = 1P/2P coin, c/d = the EX-IO board's two, active low.
            return (~(static_cast<std::uint32_t>(coin_[0] ? 1u : 0u) | (coin_[1] ? 2u : 0u))) &
                   0x0Fu;
        case 0x284:
            return ctrl_type_ & 0xF0u;
        case 0x288:
            return counters_ & 0xFFFFu;
        case 0x28C:
            return ex_pout_ & 0xFFFFu;
        default:
            // Flycast answers 0xFF for the registers it does not model (its "Unhandled read");
            // MAME returns 0. A title that probes one of them treats 0xFF as "nothing attached".
            return 0xFFu;
    }
}

void Board::write(std::uint32_t addr, std::uint32_t value, unsigned size) {
    const std::uint32_t off = (addr - kBase) & 0x7FFu;
    if (size == 4) {
        write(addr, value & 0xFFFFu, 2);
        write(addr + 2, (value >> 16) & 0xFFFFu, 2);
        return;
    }
    switch (off & ~3u) {
        case 0x284:
            ctrl_type_ = value & 0xF0u;
            return;
        case 0x288:
            counters_ = value & 0xFFFFu;
            return;
        case 0x28C:
            ex_pout_ = value & 0xFFFFu;
            return;
        default:
            return;
    }
}

void Board::set_coin(std::uint32_t player, bool pressed) {
    if (player >= 2)
        return;
    if (pressed && !coin_prev_[player])
        coin_pulse_[player] = kCoinImpulseFrames;
    coin_prev_[player] = pressed;
    if (coin_pulse_[player] > 0) {
        coin_[player] = true;
        --coin_pulse_[player];
    } else {
        coin_[player] = false;
    }
}

}  // namespace dream::aw
