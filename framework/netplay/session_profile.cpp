#include "netplay/session_profile.h"

#include <algorithm>
#include <stdexcept>

#include "dream/runtime/sdk.h"

namespace dream::netplay {

SessionProfile::SessionProfile(const char* executable, const boot::GameProfile& g,
                               const std::string& config, Adapter adapter)
    : game(g), patches(g.patches, g.texture_transform_filter), crop_enabled(adapter.crop_enabled) {
    boot::BootOptions options;
    options.config = config;
    const auto result = boot::load_boot_profile(executable, game, options, profile);
    if (result == boot::ParseResult::ExitOk) {
        cancelled = true;
        return;
    }
    if (result != boot::ParseResult::Ok)
        throw std::runtime_error("could not load game profile");
    sdk_modules = native::sdk::module_overrides();
    verify_session_data(game, profile.config, adapter.compatibility, adapter.enabled_patches,
                        profile.cartridge.get());
    // The window may read local controls and presentation preferences. The
    // simulated board never inherits personal NVRAM or local patch options.
    profile.config.atomiswave->flash_path.reset();
    // The LAN allowlist is independent of offline defaults, including new patches.
    PatchSettings settings;
    const auto enabled = adapter.enabled_patches;
    for (const auto& entry : patches.menu_entries()) {
        if (entry.option.kind == MenuOption::Kind::Bool)
            settings[entry.key] = entry.page != PatchPage::Cheats &&
                                  std::ranges::find(enabled, entry.key) != enabled.end();
        else
            settings[entry.key] = std::int64_t{0};
    }
    std::string error;
    if (!patches.configure(settings, {game.id, true, false, false}, error))
        throw std::runtime_error(error);
}

}  // namespace dream::netplay
