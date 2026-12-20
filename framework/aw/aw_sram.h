// 128 KB battery-backed SRAM at 0x00200000 (MAME's dc_atomiswave map: map(0x00200000,
// 0x0021ffff).ram()). It is plain byte-addressed RAM: the board keeps task contexts and the game's
// file system cache here, and both are read and written in 8/16/32-bit pieces.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

#include "aw/nvram_image.h"
#include "dream/runtime/mem/dc_memory.h"

namespace dream::aw {

class Sram final : public mem::MmioHandler {
public:
    static constexpr std::uint32_t kBase = 0x00200000u, kSize = 0x00020000u;

    Sram() : bytes_(kSize, 0) {}

    void capture(Checkpoint& slot) { bytes_.capture(slot); }
    void begin_boot() { bytes_.begin_boot(); }
    bool load(const std::filesystem::path& path, std::string& error);
    bool save(const std::filesystem::path& path) const;

    std::uint32_t read(std::uint32_t addr, unsigned size) override {
        ++reads_;
        note(addr, 0, size, false);
        const std::uint32_t off = (addr - kBase) & (kSize - 1);
        std::uint32_t v = 0;
        for (unsigned i = 0; i < size && off + i < kSize; ++i)
            v |= static_cast<std::uint32_t>(bytes_[off + i]) << (8 * i);
        return v;
    }

    void write(std::uint32_t addr, std::uint32_t value, unsigned size) override {
        ++writes_;
        note(addr, value, size, true);
        const std::uint32_t off = (addr - kBase) & (kSize - 1);
        for (unsigned i = 0; i < size && off + i < kSize; ++i)
            bytes_.store(off + i, static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
    }

    // Seeds the array from the console flash image so the first boot sees the same bytes the
    // runtime's console-flash mirror would have answered with. A real board's battery RAM holds
    // whatever the BIOS left there, which for the cart BIOS is its settings area.
    void seed(const std::uint8_t* src, std::uint32_t bytes) noexcept {
        for (std::uint32_t i = 0; i < bytes && i < kSize; ++i)
            bytes_.store(i, src[i]);
    }

    struct Access {
        std::uint32_t addr, value;
        unsigned size;
        bool write;
    };
    const Access* recent(unsigned& count) const noexcept {
        count = kRing;
        return ring_;
    }
    unsigned ring_next() const noexcept { return ring_next_; }

    std::uint64_t reads() const noexcept { return reads_; }
    std::uint64_t writes() const noexcept { return writes_; }

private:
    friend class Machine;
    // Last kRing accesses, newest last: a task context that comes back erased is caught by
    // looking at what the title read and wrote just before the jump.
    static constexpr unsigned kRing = 32;
    void note(std::uint32_t addr, std::uint32_t value, unsigned size, bool write) {
        ring_[ring_next_] = {addr & (kSize - 1), value, size, write};
        ring_next_ = (ring_next_ + 1) % kRing;
    }

    NvramImage bytes_;
    Access ring_[kRing]{};
    unsigned ring_next_ = 0;
    std::uint64_t reads_ = 0, writes_ = 0;
};

}  // namespace dream::aw



