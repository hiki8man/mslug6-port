#include "game.h"

#include "aw_project.h"
#ifdef DREAM_WITH_RENDERER
#include "dream/render/sprite_filter.h"
#endif
#include "game/audio/sources.h"
#include "game/i18n/translations.h"
#include "game/native/native.h"
#include "game/patches/registry.h"
#include "game/render/sprite_draws.h"
#include "game/settings/arcade_settings.h"

dream::boot::GameProfile game::profile() {
    dream::mslug6::register_translations();
    auto result = dream::project::kProfile;
    result.patches = dream::mslug6::patches::kFactories;
    result.set_native = dream::mslug6::native::set_enabled;
    result.audio_sources = dream::mslug6::audio_sources;
    result.arcade_settings = dream::mslug6::settings::make_arcade_settings;
#ifdef DREAM_DEV_INTERPRETER
    // Current resource ID. Multiple mission routes can share the same resource.
    result.scene_id = [](dream::Memory& memory) -> std::uint32_t {
        return memory.read16(0x8C3FB922u);
    };
#endif
#ifdef DREAM_WITH_RENDERER
    result.crop = {16, 16};
    result.sprite_layout = &dream::render::kPalette4SpriteLayout;
    result.enable_sprite_tags = dream::mslug6::enable_sprite_tags;
    result.capture_sprite_tags = dream::mslug6::capture_sprite_tags;
    result.capture_state = dream::mslug6::capture_sprite_state;
#endif
    return result;
}
