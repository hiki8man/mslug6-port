// Atomiswave ROM board: the cart image, its 16-bit board cipher, the 0x5F7000 control registers and
// the block source the G1 DMA engine pulls from. Behaviour follows MAME's sega/awboard.cpp
// (BSD-3-Clause, Olivier Galibert and Andreas Naive); see docs/atomiswave.md for the register map.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "dream/runtime/mem/dc_memory.h"

namespace dream::aw {

// The cart's ROM images at their board offsets (MAME dc_atomiswave.cpp ROM_LOAD addresses). Every
// file is already decrypted by tools/prepare_ms6.py; the board cipher below is what the ROM board
// applies on top of the raw chips, so the images kept here are the raw chip contents.
class CartImage final {
public:
    static constexpr std::uint32_t kEprBase = 0x00000000u, kEprSize = 0x00800000u;
    static constexpr std::uint32_t kBankBase[4] = {0x02000000u, 0x04000000u, 0x06000000u,
                                                   0x0A000000u};
    static constexpr std::uint32_t kBankSize = 0x02000000u;

    // `dir` holds ax3001p01.fmem1.bin and ax3001m01.mrom1.bin .. mrom4.bin (raw chips, not the .dec
    // form: the cipher runs at read time, exactly as on the board).
    bool load(const std::filesystem::path& dir, std::string& error);
    bool loaded() const noexcept { return !epr_.empty(); }

    // Raw little-endian 16-bit word at a byte offset of the board address space; 0 outside the
    // loaded images, which is what an unpopulated bank reads as.
    std::uint16_t raw16(std::uint32_t byte_offset) const noexcept;
    std::uint32_t extent() const noexcept;  // one past the highest loaded byte

private:
    std::vector<std::uint8_t> epr_, bank_[4];
};

// The ROM board cipher. Address is the board word address, key the cartridge key (0x82 for
// ax3001 / Metal Slug 6).
class BoardCipher final {
public:
    static std::uint16_t decrypt(std::uint16_t cipher, std::uint32_t address,
                                 std::uint8_t key) noexcept;
};

// What the G1 DMA engine needs from whatever sits on the other side of the bus.
class BoardDmaSource {
public:
    virtual ~BoardDmaSource() = default;
    // Hands out the next block: `base` points at `limit` bytes to copy, false when the source has
    // nothing left.
    virtual bool block(const std::uint8_t*& base, std::uint32_t& limit) = 0;
    virtual void advance(std::uint32_t bytes) = 0;
};

// AW_EPR_OFFSETL/H, AW_MPR_* and AW_PIO_DATA at 0x5F7000..0x5F70FF.
class RomBoard final : public mem::MmioHandler, public BoardDmaSource {
public:
    static constexpr std::uint32_t kBase = 0x005F7000u, kEnd = 0x005F7100u;

    RomBoard(const CartImage& cart, std::uint8_t key);

    std::uint32_t read(std::uint32_t addr, unsigned size) override;
    void write(std::uint32_t addr, std::uint32_t value, unsigned size) override;

    bool block(const std::uint8_t*& base, std::uint32_t& limit) override;
    void advance(std::uint32_t bytes) override;

    std::uint32_t mpr_offset() const noexcept { return mpr_offset_; }
    bool cart_checksum_ok() const noexcept { return checksum_ok_; }

    // Byte offsets inside the 0x5F7000 window as the SH-4 sees them. MAME puts the board registers
    // on a 64-bit bus with umask64(0x0000ffff0000ffff), so each 16-bit register of the board's own
    // 16-bit map occupies the low half of a 32-bit slot: submap 0x00/0x02/0x06/0x08/0x0a/0x0c/0x40
    // land at bus 0x00/0x04/0x0c/0x10/0x14/0x18/0x80.
    enum Reg : std::uint32_t {
        kEprOffsetL = 0x00,
        kEprOffsetH = 0x04,
        kMprRecordIndex = 0x0C,
        kMprFirstFileIndex = 0x10,
        kMprFileOffsetL = 0x14,
        kMprFileOffsetH = 0x18,
        kPioData = 0x80,
    };

private:
    enum Mode { kEpr, kMprRecord, kMprFile };
    void recalc(Mode mode);
    std::uint16_t decrypt16(std::uint32_t word_address) const noexcept;

    const CartImage& cart_;
    std::uint8_t key_;
    bool checksum_ok_ = true;
    std::uint32_t mpr_offset_ = 0;
    std::uint32_t epr_offset_ = 0;
    std::uint32_t mpr_record_index_ = 0, mpr_first_file_index_ = 0;
    std::uint32_t mpr_file_offset_ = 0, mpr_bank_ = 0;
    std::uint32_t dma_offset_ = 0, dma_limit_ = 0;
    std::uint16_t decrypted_[16]{};
};

}  // namespace dream::aw
