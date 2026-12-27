#pragma once

#include <filesystem>
#include <memory>

#include "dream/translator/config/game_config.h"

#include "boot/boot_cli.h"

namespace dream::rom {
struct PreparedCartridge;
}

namespace dream::boot {
struct GameProfile;

struct BootProfile {
    translator::GameConfig config;
    std::filesystem::path profile_dir;
    std::filesystem::path settings_path;
    std::shared_ptr<const rom::PreparedCartridge> cartridge;
    std::filesystem::path user_dir() const {
        return cartridge ? profile_dir.parent_path() : settings_path.parent_path();
    }
};

ParseResult load_boot_profile(const char* argv0, const GameProfile& game, BootOptions& opt,
                              BootProfile& profile);
}  // namespace dream::boot
