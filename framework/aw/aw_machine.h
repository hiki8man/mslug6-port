// The Atomiswave machine: everything a cart title needs on top of dream-recomp's Dreamcast
// hardware — the ROM board at 0x5F7000, the G1 DMA engine at 0x5F7400, the BIOS flash at
// 0x00000000 and the board window at 0x00600000.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "aw/aw_board.h"
#include "aw/aw_flash.h"
#include "aw/aw_sram.h"
#include "aw/aw_rom_board.h"
#include "aw/g1_dma.h"

namespace dream {
class System;
}

namespace dream::aw {

class Machine final {
public:
    // Returns null and fills `error` when the cart assets are missing or the wrong size.
    static std::unique_ptr<Machine> create(System& sys, const std::filesystem::path& cart_dir,
                                           const std::optional<std::filesystem::path>& flash_path,
                                           std::uint8_t key, std::span<const CartChip> chips,
                                           std::string& error, CartRegion region = {},
                                           std::shared_ptr<const CartImage> prepared = {});
    // Rebuild devices tied to the old system bus. The cartridge and battery-backed data stay live.
    void attach(System& sys);
    void capture(Checkpoint& slot);
    ~Machine();

    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    void set_coin(std::uint32_t player, bool pressed) { board_->set_coin(player, pressed); }
    void set_fast_load(bool enabled) noexcept {
        if (g1_)
            g1_->set_fast_load(enabled);
    }
    const G1Dma& g1() const noexcept { return *g1_; }
    const Flash& flash() const noexcept { return *flash_; }
    const RomBoard& rom() const noexcept { return *rom_; }
    bool save_sram() const;
    // Before guest entry only. Never replace the battery of a disk-backed board.
    bool seed_session(std::span<const std::uint8_t> image);

    // stdout at shutdown: what the board actually did, so a silent or stuck title can be read.
    void report() const;

private:
    Machine() = default;

    std::uint8_t key_ = 0;
    std::shared_ptr<const CartImage> cart_;
    std::unique_ptr<RomBoard> rom_;
    std::unique_ptr<G1Dma> g1_;
    std::unique_ptr<Flash> flash_;
    std::unique_ptr<Board> board_;
    // The 0x01000000 window the Atomiswave leaves unpopulated: the BIOS probes it and must read
    // zeros rather than fault.
    std::unique_ptr<mem::NullRegion> g2ext_;
    // 0x00200000: the battery-backed SRAM (128 KB). The board keeps task contexts here; reading the
    // console-flash mirror instead hands the title 0xFF bytes and it jumps through 0xFFFFFFFF.
    std::unique_ptr<Sram> sram_;
    std::optional<std::filesystem::path> flash_path_;
};

}  // namespace dream::aw
