// The Atomiswave's BIOS flash: a Macronix 29L001MC (1 Mbit, byte wide) at 0x00000000 and, through
// the uncached window, 0xA0000000. The board keeps its settings there and programs it on first
// boot, so the command state machine has to work, not just the array. Command set follows MAME's
// machine/intelfsh.cpp (BSD-3-Clause, Aaron Giles) and the AMD-compatible software-protect
// sequence the 29L001MC implements.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

#include "aw/nvram_image.h"
#include "dream/runtime/mem/dc_memory.h"

namespace dream::aw {

class Flash final : public mem::MmioHandler {
public:
    static constexpr std::uint32_t kBase = 0x00000000u, kSize = 0x20000u;
    static constexpr std::uint8_t kMaker = 0x04, kDevice = 0xB0;  // what the cartridge BIOS expects to find

    Flash();

    void capture(Checkpoint& slot) {
        data_.capture(slot);
        slot.keep(state_, autoselect_);
    }
    void begin_boot() {
        data_.begin_boot();
        reset_interface();
    }

    // An image of exactly kSize bytes, or nothing (an erased chip) when the file is absent.
    bool load(const std::filesystem::path& path, std::string& error);
    bool save(const std::filesystem::path& path) const;
    void reset_interface() noexcept;

    std::uint32_t read(std::uint32_t addr, unsigned size) override;
    void write(std::uint32_t addr, std::uint32_t value, unsigned size) override;

    struct Stats {
        std::uint64_t programs = 0, sector_erases = 0, chip_erases = 0, autoselects = 0,
                      resets = 0, reads = 0, writes = 0;
        // Read traffic split by 64 KB half: the settings block lives in the high half and a title
        // that spends millions of reads on one of them is spinning on a value it never sees.
        std::uint64_t reads_lo = 0, reads_hi = 0;
    };
    const Stats& stats() const noexcept { return stats_; }

private:
    friend class Machine;
    enum class State : std::uint8_t {
        kArray,
        kUnlock1,
        kUnlock2,
        kProgram,
        kErase1,
        kErase2,
        kErase3,
    };

    void write_byte(std::uint32_t addr, std::uint8_t value);
    void program_byte(std::uint32_t addr, std::uint8_t value);
    void erase_sector(std::uint32_t addr);
    void erase_chip();
    static bool is_unlock1(std::uint32_t addr) noexcept {
        // Both of the AMD software-protection addressing schemes the 8-bit parts use: the game
        // writes 0xAA to 0x555 and 0x55 to 0x2AA, while the wide 16-bit-style sequence addresses
        // 0xAAAA/0x5555. Rejecting one of them made every program command fall through and the
        // board's settings area stayed erased.
        const std::uint32_t off = addr & (kSize - 1);
        return off == 0x555u || off == 0xAAAu || off == 0x5555u || off == 0xAAAAu;
    }
    static bool is_unlock2(std::uint32_t addr) noexcept {
        const std::uint32_t off = addr & (kSize - 1);
        return off == 0x2AAu || off == 0x555u || off == 0x2AAAu || off == 0x5555u;
    }

    NvramImage data_;
    State state_ = State::kArray;
    bool autoselect_ = false;
    // Host diagnostics are fixed when the board is created and stay out of guest snapshots.
    bool read_zero_;
    bool trace_spin_;
    bool trace_writes_;
    Stats stats_;
};

}  // namespace dream::aw
