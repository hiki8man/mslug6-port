// The Atomiswave's board/modem window at 0x00600000: coin inputs, the EX-IO control type the
// BIOS latches and the coin-counter output. MAME calls this aw_modem_r/aw_modem_w
// (dc_atomiswave.cpp, LGPL-2.1+, Samuele Zannoli and others); the offsets below are its comments.
#pragma once

#include <cstdint>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/mem/dc_memory.h"

namespace dream::aw {

class Board final : public mem::MmioHandler {
public:
    static constexpr std::uint32_t kBase = 0x00600000u, kEnd = 0x00600800u;

    std::uint32_t read(std::uint32_t addr, unsigned size) override;
    void write(std::uint32_t addr, std::uint32_t value, unsigned size) override;

    // Host side: called once per guest VBlank with the raw coin button state. Converts each
    // rising edge into a fixed MAME-style PORT_IMPULSE(3) active-low pulse so holding the key
    // (or running unthrottled) never trips Atomiswave sx_Credit's 30-frame COIN ERROR check.
    void set_coin(std::uint32_t player, bool pressed);

    void capture(Checkpoint& slot) {
        slot.keep(ctrl_type_, counters_, ex_pout_);
        slot.bytes(coin_, sizeof(coin_));
        slot.bytes(coin_prev_, sizeof(coin_prev_));
        slot.bytes(coin_pulse_, sizeof(coin_pulse_));
    }

private:
    static constexpr unsigned kCoinImpulseFrames = 3;

    std::uint32_t ctrl_type_ = 0xF0;  // 0x600284: EX-IO type latch (read back what was written)
    std::uint32_t counters_ = 0;      // 0x600288: coin counters / lockouts
    std::uint32_t ex_pout_ = 0;       // 0x60028C: 3P/4P counter output
    bool coin_[2] = {false, false};   // 1P/2P coin switch, active low when read
    bool coin_prev_[2] = {false, false};
    unsigned coin_pulse_[2] = {0, 0};
};

}  // namespace dream::aw
