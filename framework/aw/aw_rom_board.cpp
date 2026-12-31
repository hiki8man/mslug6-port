// Atomiswave ROM board implementation. The register and DMA semantics are MAME's sega/awboard.cpp
// (BSD-3-Clause, Olivier Galibert and Andreas Naive); this file is the same circuit expressed
// against dream-recomp's bus.
#include "aw/aw_rom_board.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <utility>

#include "aw/chip_storage.h"
#ifdef _WIN32
#include <windows.h>
#endif

namespace dream::aw {
namespace {

// MAME's bitswap<16>(value, msb_index, ..., lsb_index): result bit (15-i) = value bit index[i].
std::uint16_t bitswap16(std::uint16_t value, const int* msb_to_lsb) noexcept {
    std::uint16_t out = 0;
    for (int i = 0; i < 16; ++i) {
        const int bit = msb_to_lsb[i];
        if ((value >> bit) & 1u)
            out |= static_cast<std::uint16_t>(1u << (15 - i));
    }
    return out;
}

constexpr int kPermutation[4][16] = {
    {14, 1, 11, 15, 7, 3, 8, 13, 0, 4, 2, 12, 6, 10, 5, 9},
    {8, 10, 1, 3, 7, 4, 11, 2, 5, 15, 6, 0, 12, 13, 9, 14},
    {4, 5, 9, 6, 1, 13, 7, 11, 10, 0, 14, 12, 8, 15, 2, 3},
    {12, 7, 11, 2, 0, 5, 15, 6, 1, 8, 14, 4, 9, 13, 3, 10},
};

struct Sboxes {
    std::uint8_t s0[32], s1[16], s2[16], s3[8];
};

constexpr Sboxes kSboxes[4] = {
    {{11, 8,  6,  25, 2,  7, 23, 28, 5,  10, 21, 20, 1, 26, 17, 19,
      14, 27, 22, 30, 15, 4, 9,  24, 31, 3,  16, 12, 0, 18, 29, 13},
     {13, 5, 9, 6, 4, 2, 11, 10, 12, 0, 8, 1, 3, 14, 15, 7},
     {1, 13, 11, 3, 8, 7, 9, 10, 12, 15, 4, 14, 0, 5, 6, 2},
     {3, 0, 5, 6, 2, 4, 1, 7}},
    {{9,  15, 28, 7,  13, 24, 2, 23, 21, 1,  22, 16, 18, 8,  17, 31,
      27, 6,  30, 12, 4,  20, 5, 19, 0,  25, 3,  29, 10, 14, 11, 26},
     {5, 2, 13, 11, 8, 6, 12, 1, 4, 3, 0, 10, 14, 15, 7, 9},
     {11, 6, 10, 0, 12, 1, 8, 14, 2, 9, 13, 3, 7, 4, 15, 5},
     {1, 5, 6, 2, 4, 7, 3, 0}},
    {{17, 25, 29, 27, 5,  11, 10, 21, 2, 8,  13, 0,  30, 3,  14, 16,
      22, 1,  7,  15, 31, 18, 4,  20, 9, 19, 26, 24, 23, 28, 12, 6},
     {15, 3, 2, 11, 7, 14, 6, 12, 1, 13, 0, 8, 9, 4, 10, 5},
     {6, 12, 5, 7, 4, 8, 2, 3, 1, 14, 13, 11, 9, 10, 0, 15},
     {5, 1, 0, 3, 4, 6, 2, 7}},
    {{7, 21, 9,  20, 10, 28, 31, 11, 16, 15, 14, 30, 27, 23, 5,  25,
      0, 22, 24, 2,  6,  17, 3,  18, 4,  12, 13, 19, 26, 1,  29, 8},
     {10, 6, 5, 1, 13, 0, 9, 2, 15, 14, 7, 11, 8, 3, 12, 4},
     {8, 6, 15, 13, 2, 7, 1, 3, 11, 0, 14, 10, 4, 5, 12, 9},
     {6, 5, 4, 1, 0, 2, 3, 7}},
};

// -1 marks the entries the published tables leave unknown; those keys never occur for a board the
// game ships on, and 0 is what MAME's array holds for them.
constexpr int kXor[16] = {0x0000, 0,      0x97CF, 0x4BE3, 0x2255, 0x8DD6, 0, 0xC6A2,
                          0xA1E8, 0xB3BF, 0x3B1A, 0x547A, 0,      0x935F, 0, 0};

// The address scramble applied before the S-boxes (MAME's second bitswap<16>).
constexpr int kAddressSwap[16] = {13, 5, 2, 14, 10, 9, 4, 15, 11, 6, 1, 12, 8, 7, 3, 0};

// Precomputed 8-bit split tables for bitswap16: 2 table lookups instead of 16-iteration bit loops.
struct SwapLut {
    std::uint16_t lo[256];
    std::uint16_t hi[256];
};

SwapLut make_swap_lut(const int* msb_to_lsb) noexcept {
    SwapLut lut{};
    for (unsigned b = 0; b < 256; ++b) {
        lut.lo[b] = bitswap16(static_cast<std::uint16_t>(b), msb_to_lsb);
        lut.hi[b] = bitswap16(static_cast<std::uint16_t>(b << 8), msb_to_lsb);
    }
    return lut;
}

const SwapLut& text_lut(unsigned pbox_idx) noexcept {
    static const SwapLut luts[4] = {
        [] {
            int rev[16];
            for (int i = 0; i < 16; ++i) rev[i] = kPermutation[0][15 - i];
            return make_swap_lut(rev);
        }(),
        [] {
            int rev[16];
            for (int i = 0; i < 16; ++i) rev[i] = kPermutation[1][15 - i];
            return make_swap_lut(rev);
        }(),
        [] {
            int rev[16];
            for (int i = 0; i < 16; ++i) rev[i] = kPermutation[2][15 - i];
            return make_swap_lut(rev);
        }(),
        [] {
            int rev[16];
            for (int i = 0; i < 16; ++i) rev[i] = kPermutation[3][15 - i];
            return make_swap_lut(rev);
        }(),
    };
    return luts[pbox_idx & 3u];
}

const SwapLut& addr_lut() noexcept {
    static const SwapLut lut = make_swap_lut(kAddressSwap);
    return lut;
}

}  // namespace

std::uint16_t BoardCipher::decrypt(std::uint16_t cipher, std::uint32_t address,
                                   std::uint8_t key) noexcept {
    const SwapLut& tl = text_lut((key >> 6) & 3u);
    const SwapLut& al = addr_lut();
    const Sboxes& ss = kSboxes[(key >> 4) & 3];

    const std::uint16_t a16 = static_cast<std::uint16_t>(address);
    std::uint16_t aux = static_cast<std::uint16_t>((tl.lo[cipher & 0xFFu] | tl.hi[cipher >> 8]) ^
                                                   (al.lo[a16 & 0xFFu] | al.hi[a16 >> 8]));

    const std::uint16_t b0 = ss.s0[aux & 0x1Fu];
    const std::uint16_t b1 = ss.s1[(aux >> 5) & 0xFu];
    const std::uint16_t b2 = ss.s2[(aux >> 9) & 0xFu];
    const std::uint16_t b3 = ss.s3[(aux >> 13) & 0x7u];

    return static_cast<std::uint16_t>(((b3 << 13) | (b2 << 9) | (b1 << 5) | b0) ^
                                      static_cast<std::uint16_t>(kXor[key & 0xF]));
}

std::shared_ptr<const std::uint8_t[]> detail::map_chip(const std::filesystem::path& path,
                                                       const CartChip& chip,
                                                       const ChipReader& consume) {
#ifdef _WIN32
    // Avoid pinning a file and reserving a whole allocation granule for tiny chips.
    const char* mode = std::getenv("AW_CART_STORAGE");
    if (chip.visible_size() < 65536 || (mode && std::strcmp(mode, "resident") == 0))
        return {};
    std::error_code ec;
    const auto volume = std::filesystem::canonical(path, ec).root_path();
    if (ec || volume.empty() || GetDriveTypeW(volume.c_str()) != DRIVE_FIXED)
        return {};

    // Deny writers and deletion for the lifetime of every alias of this image.
    // This also lets two local players share the same read-only file pages.
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return {};
    LARGE_INTEGER size{};
    HANDLE section = nullptr;
    if (GetFileSizeEx(file, &size) && size.QuadPart == chip.size)
        section = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!section) {
        CloseHandle(file);
        return {};
    }
    const auto* view = static_cast<const std::uint8_t*>(
        MapViewOfFile(section, FILE_MAP_READ, 0, 0, chip.visible_size()));
    CloseHandle(section);
    if (!view) {
        CloseHandle(file);
        return {};
    }
    std::shared_ptr<const std::uint8_t[]> image(view, [file](const std::uint8_t* p) {
        UnmapViewOfFile(p);
        CloseHandle(file);
    });
    if (consume) {
        // Check the same locked object via buffered reads. Walking the view for
        // CRC would put every chip page into the process working set at boot.
        std::vector<std::uint8_t> buf(256 * 1024);
        for (auto left = chip.size; left;) {
            const auto want = std::min(left, static_cast<std::uint32_t>(buf.size()));
            DWORD got = 0;
            if (!ReadFile(file, buf.data(), want, &got, nullptr) || got != want)
                return {};
            consume({buf.data(), want});
            left -= want;
        }
    }
    return image;
#else
    // A shared POSIX mapping cannot prevent a concurrent write or truncation.
    (void)path;
    (void)chip;
    (void)consume;
    return {};
#endif
}

bool CartImage::load(const std::filesystem::path& dir, std::span<const CartChip> chips,
                     std::string& error, CartRegion region) {
    const auto extent = region.checked_extent(chips);
    if (!extent) {
        error = "cart: invalid ROM layout or region";
        return false;
    }

    std::vector<Chip> loaded;
    loaded.reserve(chips.size());
    for (const CartChip& chip : chips) {
        const auto path = dir / chip.filename;
        if (auto mapped = detail::map_chip(path, chip)) {
            loaded.push_back({chip.offset, chip.visible_size(), std::move(mapped)});
            continue;
        }
        const auto utf8_path = path.u8string();
        const std::string label(utf8_path.begin(), utf8_path.end());
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file || file.tellg() != chip.size) {
            error =
                "cart: cannot open " + label + " as a " + std::to_string(chip.size) + "-byte ROM";
            return false;
        }
        const auto length = chip.visible_size();
        auto bytes = std::make_shared_for_overwrite<std::uint8_t[]>(length);
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(bytes.get()), length)) {
            error = "cart: could not read " + label;
            return false;
        }
        loaded.push_back({chip.offset, length, std::move(bytes)});
    }
    chips_ = std::move(loaded);
    extent_ = extent;
    fill_word_ = static_cast<std::uint16_t>(region.fill * 0x101u);
    return true;
}

bool CartImage::bind(std::span<const CartChip> chips,
                     std::span<const std::shared_ptr<const std::uint8_t[]>> storage,
                     CartRegion region, std::string& error) {
    const auto extent = region.checked_extent(chips);
    if (!extent || storage.size() != chips.size()) {
        error = "cart: invalid memory layout";
        return false;
    }
    std::vector<Chip> loaded;
    loaded.reserve(chips.size());
    for (std::size_t i = 0; i < chips.size(); ++i) {
        if (!storage[i]) {
            error = "cart: missing chip buffer";
            return false;
        }
        loaded.push_back({chips[i].offset, chips[i].visible_size(), storage[i]});
    }
    chips_ = std::move(loaded);
    extent_ = extent;
    fill_word_ = static_cast<std::uint16_t>(region.fill * 0x101u);
    return true;
}

std::uint16_t CartImage::raw16(std::uint32_t byte_offset) const noexcept {
    for (const Chip& chip : chips_) {
        if (byte_offset < chip.offset)
            break;
        const auto offset = byte_offset - chip.offset;
        if (offset < chip.length - 1)
            return static_cast<std::uint16_t>(chip.bytes[offset] | (chip.bytes[offset + 1] << 8));
    }
    return byte_offset < extent_ ? fill_word_ : std::uint16_t{0};
}

RomBoard::RomBoard(const CartImage& cart, std::uint8_t key) : cart_(cart), key_(key) {
    // The header holds the MPR area offset, encrypted like everything else on the board.
    mpr_offset_ = decrypt16(0x58 / 2) | (static_cast<std::uint32_t>(decrypt16(0x5A / 2)) << 16);
    recalc(kEpr);
}

std::uint16_t RomBoard::decrypt16(std::uint32_t word_address) const noexcept {
    return BoardCipher::decrypt(cart_.raw16(word_address * 2), word_address, key_);
}

std::uint32_t RomBoard::read(std::uint32_t addr, unsigned size) {
    const std::uint32_t off = (addr - kBase) & 0xFFu;
    // Each 16-bit board register occupies its own 32-bit slot on the bus (see the Reg enum), so a
    // 32-bit access covers one register and reads the next one as zero.
    if (size == 4) {
        const std::uint32_t lo = read(kBase + (off & ~3u), 2);
        const std::uint32_t hi = read(kBase + (off & ~3u) + 2u, 2);
        return (hi << 16) | lo;
    }
    switch (off & ~1u) {
        case kEprOffsetL:
            return decrypt16(epr_offset_);
        case kEprOffsetH:
            return decrypt16(epr_offset_ + 1);
        case kPioData: {  // AW_PIO_DATA: raw word straight out of the board address space
            std::uint32_t roffset = epr_offset_ & 0x3FFFFFFu;
            if (roffset >= (mpr_offset_ / 2))
                roffset += mpr_bank_ * 0x4000000u;
            return cart_.raw16(roffset * 2);
        }
        default:
            return 0;
    }
}

void RomBoard::write(std::uint32_t addr, std::uint32_t value, unsigned size) {
    const std::uint32_t off = (addr - kBase) & 0xFFu;
    if (std::getenv("DREAM_AW_BOARD_TRACE"))
        std::fprintf(stderr, "board write addr=%05x off=%02x size=%u value=%08x\n", addr, off, size,
                     value);
    if (size == 4) {
        write(kBase + (off & ~3u), value & 0xFFFFu, 2);
        write(kBase + (off & ~3u) + 2u, (value >> 16) & 0xFFFFu, 2);
        return;
    }
    const std::uint16_t v = static_cast<std::uint16_t>(value);
    switch (off & ~1u) {
        case kEprOffsetL:
            epr_offset_ = (epr_offset_ & 0xFFFF0000u) | v;
            recalc(kEpr);
            return;
        case kEprOffsetH:
            epr_offset_ = (epr_offset_ & 0x0000FFFFu) | (static_cast<std::uint32_t>(v) << 16);
            recalc(kEpr);
            return;
        case kMprRecordIndex:
            mpr_record_index_ = v;
            recalc(kMprRecord);
            return;
        case kMprFirstFileIndex:
            mpr_first_file_index_ = v;
            recalc(kMprFile);
            return;
        case kMprFileOffsetL:
            mpr_file_offset_ = (mpr_file_offset_ & 0xFFFF0000u) | v;
            recalc(kMprFile);
            return;
        case kMprFileOffsetH:
            mpr_file_offset_ =
                (mpr_file_offset_ & 0x0000FFFFu) | (static_cast<std::uint32_t>(v) << 16);
            recalc(kMprFile);
            return;
        case kPioData:  // bank select: only meaningful when the EPR pointer sits at the end
            if (epr_offset_ == 0x7FFFFF)
                mpr_bank_ = v & 3u;
            return;
        default:
            return;
    }
}

void RomBoard::recalc(Mode mode) {
    switch (mode) {
        case kEpr:
            dma_offset_ = epr_offset_ * 2;
            dma_limit_ = mpr_offset_;
            break;
        case kMprRecord:
            dma_offset_ = mpr_offset_ + mpr_record_index_ * 0x40;
            dma_limit_ = std::min(0x8000000u, cart_.extent());
            break;
        case kMprFile: {
            // The first file record holds the absolute offset the rest are relative to.
            const std::uint32_t record =
                (mpr_bank_ * 0x8000000u + mpr_offset_ + mpr_first_file_index_ * 0x40 + 8) / 2;
            std::uint32_t file_offset =
                decrypt16(record) | (static_cast<std::uint32_t>(decrypt16(record + 1)) << 16);
            file_offset = (mpr_offset_ + file_offset + mpr_file_offset_ * 2) & 0x7FFFFFFu;
            dma_offset_ = file_offset;
            dma_limit_ = std::min(0x8000000u, cart_.extent());
            break;
        }
    }
    if (dma_offset_ >= mpr_offset_) {
        const std::uint32_t bank_base = mpr_bank_ * 0x8000000u;
        dma_offset_ += bank_base;
        dma_limit_ = std::min(dma_limit_ + bank_base, cart_.extent());
    }
    dma_limit_ = std::max(dma_limit_, dma_offset_);
    if (std::getenv("DREAM_AW_BOARD_TRACE"))
        std::fprintf(
            stderr,
            "board mode=%d epr=%06x rec=%u first=%u foff=%06x bank=%u -> off=%08x lim=%08x\n",
            static_cast<int>(mode), epr_offset_, mpr_record_index_, mpr_first_file_index_,
            mpr_file_offset_, mpr_bank_, dma_offset_, dma_limit_);
}

bool RomBoard::block(const std::uint8_t*& base, std::uint32_t& limit) {
    if (dma_offset_ >= dma_limit_) {
        base = nullptr;
        limit = 0;
        return false;
    }
    const std::uint32_t word = dma_offset_ / 2;
    for (int i = 0; i < 16; ++i) decrypted_[i] = decrypt16(word + static_cast<std::uint32_t>(i));
    base = reinterpret_cast<const std::uint8_t*>(decrypted_);
    limit = 32;
    return true;
}

void RomBoard::advance(std::uint32_t bytes) {
    dma_offset_ += bytes;
}

}  // namespace dream::aw
