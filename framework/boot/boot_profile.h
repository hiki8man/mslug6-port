#pragma once

#include <filesystem>

#include "dream/translator/config/game_config.h"

#include "boot/boot_cli.h"

namespace dream::boot {
struct GameProfile;

struct BootProfile {
    translator::GameConfig config;
    std::filesystem::path profile_dir;
    std::filesystem::path settings_path;
};

ParseResult load_boot_profile(const char* argv0, const GameProfile& game, BootOptions& opt,
                              BootProfile& profile);
}  // namespace dream::boot
