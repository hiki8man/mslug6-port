#include "game.h"

#include "aw_project.h"
#ifdef DREAM_WITH_RENDERER
#include "dream/render/sprite_filter.h"
#include "dream/render/texture.h"

#include "video_filters.h"
#endif
#include "game/audio/sources.h"
#include "game/hooks/p2_60fps.h"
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
    result.video_filters = game::video::filters;
#ifndef DREAM_EXTRA_FILTERS
    result.video_filters.enabled = false;
#endif
    result.sprite_layout = &dream::render::kPalette4SpriteLayout;
    result.enable_sprite_tags = dream::mslug6::enable_sprite_tags;
    result.capture_sprite_tags = dream::mslug6::capture_sprite_tags;
    result.capture_state = [](dream::Checkpoint& slot) {
        dream::mslug6::capture_sprite_state(slot);
        dream::mslug6::p2::capture_pending_textures(slot);
    };
    result.texture_transform_filter = [](const dream::render::TextureInfo& t) {
        return t.width == 256 && t.height == 256 && t.vq && !t.mipmapped &&
               t.format == dream::render::PixelFormat::Rgb565;
    };
    // The Mission 5-06 translation entry changed the embedded profile. The x64
    // disk layout is unchanged. Pin both ends to the tested MSVC builds.
    result.accept_legacy_slot = [](std::uint64_t stored, std::uint64_t current) {
        return stored == 0x04d848089080fd96ull && current == 0xe9482c8a6c90c082ull;
    };
#endif
    return result;
}
