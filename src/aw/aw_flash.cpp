#include "aw/aw_flash.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>

namespace dream::aw {

Flash::Flash() : data_(kSize, 0xFF) {}

void Flash::reset_interface() noexcept {
    state_ = State::kArray;
    autoselect_ = false;
}

bool Flash::load(const std::filesystem::path& path, std::string& error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        data_.assign(kSize, 0xFF);  // an unprogrammed chip: the board writes its defaults
        return true;
    }
    std::vector<std::uint8_t> raw{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
    if (raw.size() != kSize) {
        error = "flash: " + path.string() + " is " + std::to_string(raw.size()) +
                " bytes, expected " + std::to_string(kSize);
        return false;
    }
    data_ = std::move(raw);
    return true;
}

bool Flash::save(const std::filesystem::path& path) const {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f)
        return false;
    f.write(reinterpret_cast<const char*>(data_.data()),
            static_cast<std::streamsize>(data_.size()));
    return static_cast<bool>(f);
}

std::uint32_t Flash::read(std::uint32_t addr, unsigned size) {
    ++stats_.reads;
    if (std::getenv("DREAM_AW_FLASH_ZERO"))
        return 0;
    if (std::getenv("DREAM_AW_FLASH_SPIN") && stats_.reads % 2000000u == 0)
        std::fprintf(stderr, "flash spin read addr=%05x size=%u\n", addr & (kSize - 1), size);
    if ((addr & 0x10000u) != 0)
        ++stats_.reads_hi;
    else
        ++stats_.reads_lo;
    const std::uint32_t off = addr & (kSize - 1);
    if (autoselect_) {
        // ID mode: address 0 is the maker, 1 the device; protected-sector bits read back as zero.
        std::uint32_t id = 0;
        for (std::uint32_t i = 0; i < size; ++i) {
            const std::uint32_t a = (off + i) & (kSize - 1);
            const std::uint8_t v = a == 0 ? kMaker : (a == 1 ? kDevice : 0x00);
            id |= static_cast<std::uint32_t>(v) << (8 * i);
        }
        return id;
    }
    std::uint32_t value = 0;
    for (std::uint32_t i = 0; i < size; ++i)
        value |= static_cast<std::uint32_t>(data_[(off + i) & (kSize - 1)]) << (8 * i);
    return value;
}

void Flash::write(std::uint32_t addr, std::uint32_t value, unsigned size) {
    ++stats_.writes;
    // The 29L001MC is byte wide: a wider store is a sequence of byte writes, each of which may be a
    // command or data.
    for (unsigned i = 0; i < size; ++i)
        write_byte(addr + i, static_cast<std::uint8_t>((value >> (8 * i)) & 0xFFu));
}

void Flash::write_byte(std::uint32_t addr, std::uint8_t v) {
    const std::uint32_t off = addr & (kSize - 1);
    if (std::getenv("DREAM_AW_FLASH_DEBUG")) {
        static unsigned shown = 0;
        if (shown < 80) {
            ++shown;
            std::fprintf(stderr, "flash w %05x = %02x (state %d, u1=%d u2=%d, this=%p)\n", off, v,
                         static_cast<int>(state_), static_cast<int>(is_unlock1(off)),
                         static_cast<int>(is_unlock2(off)), static_cast<const void*>(this));
        }
    }
    switch (state_) {
        case State::kArray:
            if (v == 0xAAu && is_unlock1(off)) {
                state_ = State::kUnlock1;
                return;
            }
            return;  // a plain store to a flash array does nothing without the unlock sequence
        case State::kUnlock1:
            state_ = (v == 0x55u && is_unlock2(off)) ? State::kUnlock2 : State::kArray;
            return;
        case State::kUnlock2:
            switch (v) {
                case 0xA0u:  // program: the next store is the data byte
                    state_ = State::kProgram;
                    return;
                case 0x80u:  // erase setup
                    state_ = State::kErase1;
                    return;
                case 0x90u:  // autoselect
                    autoselect_ = true;
                    ++stats_.autoselects;
                    state_ = State::kArray;
                    return;
                case 0xF0u:  // reset
                    autoselect_ = false;
                    ++stats_.resets;
                    state_ = State::kArray;
                    return;
                case 0xAAu:  // a new sequence starts with the same first unlock
                    state_ = is_unlock1(off) ? State::kUnlock1 : State::kArray;
                    return;
                default:
                    state_ = State::kArray;
                    return;
            }
        case State::kProgram:
            program_byte(off, v);
            state_ = State::kArray;
            return;
        case State::kErase1:
            state_ = (v == 0xAAu && is_unlock1(off)) ? State::kErase2 : State::kArray;
            return;
        case State::kErase2:
            state_ = (v == 0x55u && is_unlock2(off)) ? State::kErase3 : State::kArray;
            return;
        case State::kErase3:
            if (v == 0x30u) {
                erase_sector(off);
                ++stats_.sector_erases;
            } else if (v == 0x10u) {
                erase_chip();
                ++stats_.chip_erases;
            }
            state_ = State::kArray;
            return;
    }
}

void Flash::program_byte(std::uint32_t addr, std::uint8_t value) {
    // Programming can only clear bits, and the board is done instantly here, so a polling loop
    // reads back the byte it wrote on its first pass.
    if (std::getenv("DREAM_AW_FLASH_DEBUG")) {
        static unsigned shown = 0;
        if (shown < 12) {
            ++shown;
            std::fprintf(stderr, "flash program %05x = %02x\n", addr & (kSize - 1), value);
        }
    }
    data_[addr & (kSize - 1)] &= value;
    ++stats_.programs;
}

void Flash::erase_sector(std::uint32_t addr) {
    // The 1 Mbit parts use a bottom-boot layout, not equal 64 KB sectors: one 64 KB array sector
    // followed by boot sectors of 32/8/8/16 KB. Erasing "the sector containing 0x1C000" must leave
    // the settings block at 0x10000 alone -- Metal Slug 6 erases both in the same boot, and a
    // uniform 64 KB map wipes the settings it just wrote, after which the title jumps through a
    // pointer it read back as 0xFF.
    struct Sector {
        std::uint32_t start, len;
    };
    static constexpr Sector kSectors[] = {
        {0x00000u, 0x10000u}, {0x10000u, 0x8000u}, {0x18000u, 0x2000u},
        {0x1A000u, 0x2000u},  {0x1C000u, 0x4000u},
    };
    const std::uint32_t off = addr & (kSize - 1);
    for (const Sector& s : kSectors) {
        if (off < s.start || off >= s.start + s.len)
            continue;
        if (std::getenv("DREAM_AW_FLASH_DEBUG"))
            std::fprintf(stderr, "flash erase sector cmd=%05x -> %05x..%05x\n", off, s.start,
                         s.start + s.len - 1);
        std::fill(data_.begin() + s.start, data_.begin() + s.start + s.len,
                  static_cast<std::uint8_t>(0xFF));
        return;
    }
}

void Flash::erase_chip() {
    std::fill(data_.begin(), data_.end(), static_cast<std::uint8_t>(0xFF));
}

}  // namespace dream::aw



