#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "dream/runtime/audio_levels.h"

#include "boot/arcade_settings.h"
#include "patches/patches.h"

namespace dream {
class Memory;
}

namespace dream::aw {
struct CartChip;
}

namespace dream::rom {
struct Cartridge;
}

namespace dream::boot {

struct GameProfile {
    std::string_view id;
    const char* title;
    std::span<const aw::CartChip> cart;
    std::span<const PatchFactory> patches;
    const rom::Cartridge* cartridge = nullptr;
    const char* embedded_config = nullptr;
    void (*set_native)(bool) = nullptr;
    ArcadeSettingsFactory arcade_settings = nullptr;
    void (*enable_sprite_tags)(bool) = nullptr;
    std::vector<std::uint32_t> (*capture_sprite_tags)(std::span<const std::uint32_t>) = nullptr;
    void (*capture_state)(Checkpoint&) = nullptr;
    AudioSources (*audio_sources)(Memory&) = nullptr;
#ifdef DREAM_DEV_INTERPRETER
    std::uint32_t (*scene_id)(Memory&) = nullptr;
#endif
};

int run_game(int argc, char** argv, const GameProfile& game);

}  // namespace dream::boot
