#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "dream/runtime/audio_levels.h"

#include "session/arcade_settings.h"
#ifdef DREAM_WITH_RENDERER
#include "dream/render/presentation.h"
#include "dream/render/submission.h"
#include "dream/render/video_options.h"

#include "session/lobby.h"
#endif
#include "patches/patches.h"

namespace dream {
class Memory;
}

namespace dream::aw {
struct CartChip;
}

namespace dream::render {
struct SpriteLayout;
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
#ifdef DREAM_WITH_RENDERER
    // Authorize only identity pairs with interchangeable machine and frame layouts.
    bool (*accept_legacy_slot)(std::uint64_t stored, std::uint64_t current) = nullptr;
    bool show_master_volume = false;
    AudioMenu audio_menu() const noexcept {
        if (audio_sources)
            return AudioMenu::Groups;
        return show_master_volume ? AudioMenu::Master : AudioMenu::Hidden;
    }
    render::VerticalCrop crop{};
    const render::SpriteLayout* sprite_layout = nullptr;
    LobbyExit (*open_lobby)(Live&, const std::string&, StartMatch&) = nullptr;
#endif
#ifdef DREAM_DEV_INTERPRETER
    std::uint32_t (*scene_id)(Memory&) = nullptr;
#endif
    // A stable superset of all texture types any registered patch may change.
    // Omit it to keep dispatching every decoded texture to legacy patches.
    TextureTransformFilter texture_transform_filter = nullptr;
#ifdef DREAM_WITH_RENDERER
    render::RenderProfile render{};
    render::VideoFilterProfile video_filters{};
#endif
};

}  // namespace dream::boot
