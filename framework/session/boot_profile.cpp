#include "session/boot_profile.h"

#include <cstdio>
#include <string>
#include <utility>

#include "dream/log_settings.h"

#include "rom/rom_setup.h"
#include "session/game_profile.h"

namespace dream::boot {

// Both boot entry points pass through here, including a directly started lobby.
// Reboots and matches retain the original file and never reconfigure live workers.
static void start_logging(const char* argv0, const GameProfile& game,
                          const std::filesystem::path& settings = {}) noexcept {
    if (log::started())
        return;
    try {
        const auto dir = rom::executable_dir(argv0);
        if (dir.empty())
            return;
        auto config = settings.empty() ? dir / "config.toml" : settings;
        if (settings.empty() && !std::filesystem::exists(config))
            config = dir / "data" / "config.toml";
        log::start(dir / "logs", log::read_settings(config), game.title);
    } catch (...) {
        // A missing or unwritable diagnostics directory is nonfatal.
    }
}

ParseResult load_boot_profile(const char* argv0, const GameProfile& game, BootOptions& opt,
                              BootProfile& profile) {
    const bool portable = opt.config.empty();
    profile.cartridge.reset();
    if (portable)
        start_logging(argv0, game);
    if (!game.cartridge || !game.embedded_config || game.cart.empty()) {
        DREAM_LOG_ERROR(AW, "Missing linked cartridge profile");
        std::fprintf(stderr, "atomiswave: missing linked cartridge profile\n");
        return ParseResult::Error;
    }
    auto& cfg = profile.config;
    std::string error;
    // The compiled program fixes its memory map. A developer config may relocate files
    // or change operator options, but it cannot change the addresses in emitted code.
    translator::GameConfig linked;
    if (!translator::parse_game_config(game.embedded_config, {}, linked, error)) {
        DREAM_LOG_ERROR(AW, "Invalid embedded game profile");
        std::fprintf(stderr, "invalid embedded game profile: %s\n", error.c_str());
        return ParseResult::Error;
    }
    if (linked.id != game.id || !linked.atomiswave) {
        DREAM_LOG_ERROR(AW, "Incompatible embedded profile");
        std::fprintf(stderr, "atomiswave: incompatible embedded profile: %s\n", linked.id.c_str());
        return ParseResult::Error;
    }
    if (portable) {
        cfg = std::move(linked);
    } else {
        if (!translator::load_game_config(opt.config, cfg, error)) {
            std::fprintf(stderr, "%s\n", error.c_str());
            return ParseResult::Error;
        }
        if (cfg.id != game.id || !cfg.atomiswave) {
            std::fprintf(stderr, "atomiswave: incompatible game profile: %s\n", cfg.id.c_str());
            return ParseResult::Error;
        }
        if (cfg.entry != linked.entry || cfg.load_address != linked.load_address ||
            cfg.link_address != linked.link_address) {
            std::fprintf(stderr,
                         "atomiswave: binary entry/load/link addresses differ from the "
                         "linked game profile. Rebuild after changing the memory map.\n");
            return ParseResult::Error;
        }
        profile.profile_dir = std::filesystem::path(opt.config).parent_path();
    }
    auto& board = *cfg.atomiswave;
    board.key = game.cartridge->key;
    if (portable) {
        auto& data = profile.profile_dir;
        profile.cartridge = rom::prepare(argv0, *game.cartridge, data);
        if (!profile.cartridge) {
            DREAM_LOG_WARN(AW, "Cartridge preparation cancelled or incomplete");
#ifdef DREAM_WITH_RENDERER
            return ParseResult::ExitOk;  // User closed the cartridge prompt.
#else
            return ParseResult::Error;
#endif
        }
#ifdef DREAM_WITH_RENDERER
        opt.window_mode = true;
#endif
        cfg.binary_path.clear();  // The program lives in the same verified image as the board.
        board.cart_dir = data;
        const auto nvram = host::launcher ? host::launcher->nvram : profile.user_dir() / "nvram";
        board.flash_path = nvram / "aw_flash.bin";
    }
#ifndef DREAM_WITH_RENDERER
    if (opt.window_mode) {
        std::fprintf(stderr, "this build has no window renderer\n");
        return ParseResult::Error;
    }
#endif
    // Keep data/ read-only after discovery. Import previous settings without
    // replacing the root config or removing a user's original.
    profile.settings_path = portable && host::launcher
                                ? host::launcher->settings
                                : board.cart_dir.parent_path() / "config.toml";
    if (portable) {
        const auto legacy = board.cart_dir / "config.toml";
        std::error_code ec;
        if (!std::filesystem::exists(profile.settings_path, ec) && !ec &&
            std::filesystem::is_regular_file(legacy, ec)) {
            std::filesystem::copy_file(legacy, profile.settings_path, ec);
            if (ec && !std::filesystem::exists(profile.settings_path, ec))
                profile.settings_path = legacy;
        }
    } else {
        start_logging(argv0, game, profile.settings_path);
    }
    DREAM_LOG_INFO(AW, "Cartridge configured source=%s", portable ? "portable" : "developer");
    return ParseResult::Ok;
}

}  // namespace dream::boot
