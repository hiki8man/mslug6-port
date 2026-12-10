#pragma once

#include <span>

#include "runtime/boot/arcade_settings.h"
#include "runtime/boot/patches/patches.h"

namespace dream::aw {
struct CartChip;
}

namespace dream::translator {
struct GameConfig;
}

namespace dream::boot {

struct GameProfile {
    std::string_view id;
    const char* title;
    std::span<const aw::CartChip> cart;
    std::span<const PatchFactory> patches;
    // A game may supply a portable boot path when the command line omits --config.
    bool (*prepare_rom)(const char*, translator::GameConfig&, std::string&) = nullptr;
    void (*set_native)(bool) = nullptr;
    ArcadeSettingsFactory arcade_settings = nullptr;
};

int run_game(int argc, char** argv, const GameProfile& game);

}  // namespace dream::boot
