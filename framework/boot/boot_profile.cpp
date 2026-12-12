#include "boot/boot_profile.h"

#include <cstdio>
#include <string>
#include <utility>

#include "boot/boot.h"
#include "rom/rom_setup.h"

namespace dream::boot {

ParseResult load_boot_profile(const char* argv0, const GameProfile& game, BootOptions& opt,
                              BootProfile& profile) {
    if (!game.cartridge || !game.embedded_config || game.cart.empty()) {
        std::fprintf(stderr, "atomiswave: missing linked cartridge profile\n");
        return ParseResult::Error;
    }
    auto& cfg = profile.config;
    std::string error;
    const bool portable = opt.config.empty();
    // The compiled program fixes its memory map. A developer config may relocate files
    // or change operator options, but it cannot change the addresses in emitted code.
    translator::GameConfig linked;
    if (!translator::parse_game_config(game.embedded_config, {}, linked, error)) {
        std::fprintf(stderr, "invalid embedded game profile: %s\n", error.c_str());
        return ParseResult::Error;
    }
    if (linked.id != game.id || !linked.atomiswave) {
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
        if (!rom::prepare(argv0, *game.cartridge, data)) {
#ifdef DREAM_WITH_RENDERER
            return ParseResult::ExitOk;  // User closed the cartridge prompt.
#else
            return ParseResult::Error;
#endif
        }
#ifdef DREAM_WITH_RENDERER
        opt.window_mode = true;
#endif
        cfg.binary_path = data / game.cartridge->payload_filename;
        board.cart_dir = data / "cart";
        board.flash_path = data / "nvram" / "aw_flash.bin";
    }
#ifndef DREAM_WITH_RENDERER
    if (opt.window_mode) {
        std::fprintf(stderr, "this build has no window renderer\n");
        return ParseResult::Error;
    }
#endif
    // Source builds keep writable state under local/. Packages keep it under data/.
    profile.settings_path = board.cart_dir.parent_path() / "config.toml";
    return ParseResult::Ok;
}

}  // namespace dream::boot
