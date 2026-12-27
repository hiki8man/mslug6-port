// Atomiswave ROM board: the cart image, its 16-bit board cipher, the 0x5F7000 control registers and
// the block source the G1 DMA engine pulls from. Behaviour follows MAME's sega/awboard.cpp
// (BSD-3-Clause, Olivier Galibert and Andreas Naive); see docs/atomiswave.md for the register map.
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/mem/dc_memory.h"

namespace dream::aw {

struct CartChip {
    const char* filename;
    std::uint32_t offset;
    std::uint32_t size;             // Full dump length, including any unmapped suffix.
    std::uint32_t mapped_size = 0;  // Zero maps the entire file.

    constexpr std::uint32_t visible_size() const noexcept {
        return mapped_size ? mapped_size : size;
    }
};

struct CartRegion {
    std::uint32_t size = 0;  // Zero ends the region at the last mapped word.
    std::uint8_t fill = 0;

    // Both the package verifier and the board loader use the same mapping rules.
    // A zero result indicates an invalid or empty layout.
    template <typename Chip>
    constexpr std::uint32_t checked_extent(std::span<const Chip> chips) const noexcept {
        if (chips.empty() || chips.front().offset || chips.front().visible_size() < 0x5Cu ||
            (size & 1u) || (fill != 0 && fill != 0xFF))
            return 0;
        const auto limit = size ? size : UINT32_MAX;
        std::uint32_t end = 0;
        for (const CartChip& chip : chips) {
            const auto length = chip.visible_size();
            if (!chip.filename || !length || length > chip.size ||
                ((chip.offset | chip.size | length) & 1u) || chip.offset < end ||
                chip.offset > limit || length > limit - chip.offset)
                return 0;
            end = chip.offset + length;
        }
        return size ? size : end;
    }
};

// Mapped ranges may share a read-only archive block. Holes return the fill word.
class CartImage final {
public:
    bool load(const std::filesystem::path& dir, std::span<const CartChip> chips, std::string& error,
              CartRegion region = {});

    // Each element owns the first byte of a chip (an alias is allowed).
    bool bind(std::span<const CartChip> chips,
              std::span<const std::shared_ptr<const std::uint8_t[]>> storage,
              CartRegion region, std::string& error);

    std::uint16_t raw16(std::uint32_t byte_offset) const noexcept;
    std::uint32_t extent() const noexcept { return extent_; }

private:
    struct Chip {
        std::uint32_t offset;
        std::uint32_t length;
        std::shared_ptr<const std::uint8_t[]> bytes;
    };
    std::vector<Chip> chips_;
    std::uint32_t extent_ = 0;
    std::uint16_t fill_word_ = 0;
};

// The ROM board cipher takes a board word address and the cartridge key.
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

    void capture(Checkpoint& slot) {
        // The cart is immutable. block() regenerates its 32-byte output from the cursor.
        slot.keep(epr_offset_, mpr_record_index_, mpr_first_file_index_, mpr_file_offset_,
                  mpr_bank_, dma_offset_, dma_limit_);
    }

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
