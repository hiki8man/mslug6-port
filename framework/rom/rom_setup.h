#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "aw/aw_rom_board.h"

namespace dream::rom {

std::filesystem::path executable_dir(const char* argv0);

struct ChipSpec : aw::CartChip {
    std::uint32_t expected_crc;
};

// The EPR containing the boot header is the first chip. All names are basenames.
struct Cartridge {
    std::span<const ChipSpec> chips;
    std::uint8_t key;
    std::uint32_t payload_offset;
    std::uint32_t payload_size;
    std::string_view payload_filename;
    std::uint32_t region_size = 0;
    std::uint8_t fill = 0;

    constexpr aw::CartRegion region() const noexcept { return {region_size, fill}; }
};

// Check existing files without extracting, repairing or writing any user data.
bool verify_prepared(const std::filesystem::path& cart_dir, const Cartridge& cart,
                     const std::filesystem::path& payload, std::uint32_t payload_crc,
                     std::string& error);

// Program and mapped chip bytes belong to the process, never to a snapshot.
struct PreparedCartridge {
    std::shared_ptr<const aw::CartImage> image;
    std::vector<char> program;
    std::uint32_t program_crc = 0;
};

bool valid_cartridge(const Cartridge& cart);
std::shared_ptr<const PreparedCartridge> load_cartridge(const std::filesystem::path& root,
                                                        const Cartridge& cart, std::string& error);
std::shared_ptr<const PreparedCartridge> prepare(const char* argv0, const Cartridge& cart,
                                                 std::filesystem::path& data_dir);

}  // namespace dream::rom
