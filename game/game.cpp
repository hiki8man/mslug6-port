#include "game.h"

#include "aw_project.h"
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
    result.arcade_settings = dream::mslug6::settings::make_arcade_settings;
#ifdef DREAM_WITH_RENDERER
    result.enable_sprite_tags = dream::mslug6::enable_sprite_tags;
    result.capture_sprite_tags = dream::mslug6::capture_sprite_tags;
    result.capture_state = dream::mslug6::capture_sprite_state;
#endif
    return result;
}
