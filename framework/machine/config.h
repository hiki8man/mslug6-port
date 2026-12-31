#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "aw/aw_rom_board.h"

namespace dream::boot {

// Resolved inputs only. The machine library needs neither the translator's
// discovery settings nor a particular renderer, command line or game adapter.
struct MachineConfig {
    struct Cartridge {
        std::filesystem::path cart_dir;
        std::optional<std::filesystem::path> flash_path;
        std::uint8_t key = 0;
        std::span<const aw::CartChip> chips;
        aw::CartRegion region{};
        std::shared_ptr<const aw::CartImage> image;
    };
    std::optional<Cartridge> atomiswave;
    std::optional<std::filesystem::path> disc_image;
    std::string region;
    std::filesystem::path binary_path;
    // If supplied, the owner keeps these bytes alive for the whole boot.
    std::optional<std::span<const char>> program;
    std::uint32_t load_address = 0, link_address = 0, entry = 0, payload_size = 0;

    std::string bios_image, flash_image, vmu;
    std::string presses, record_input, replay_input;
    std::string dump_ta, dump_vram;
    std::uint64_t dump_ta_frame = 0, dump_ta_at_frame = 0;
    std::optional<std::uint64_t> rtc_seed;
    bool no_create_vmu = false;
    bool accurate_load = false;
    bool stop_on_ta = false;
    bool window_mode = false;
    bool audio = false;
    bool no_audio = false;
    bool record_wav = false;
};

}  // namespace dream::boot
