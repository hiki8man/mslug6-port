#include "host/startup.h"

#include <fstream>
#include <string_view>
#include <toml.hpp>

#include "dream/log_settings.h"

namespace dream::host {
namespace fs = std::filesystem;

Command command(int argc, char** argv) noexcept {
    if (argc == 2) {
        const std::string_view arg(argv[1]);
        if (arg == "--version")
            return Command::Version;
        if (arg == "--framework-info")
            return Command::Info;
        if (arg == "--aot-probe")
            return Command::Probe;
        if (arg == "--help" || arg == "-h")
            return Command::Help;
    }
    return Command::Play;
}

// Look up diagnostics before loading any game module. Do not provision a
// cartridge, import legacy settings or interpret game-specific fields here.
static fs::path logging_config(const Paths& paths, int argc, char** argv, bool netplay_driver,
                               bool integrated_lobby) {
    std::error_code ec;
    fs::path profile;
    bool explicit_config = false;
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string_view(argv[i]) == "--config") {
            profile = argv[++i];
            explicit_config = true;
        }
    }
    if (!explicit_config) {
        const bool netplay = netplay_driver || (integrated_lobby && argc > 1 &&
                                                (std::string_view(argv[1]) == "--lobby" ||
                                                 std::string_view(argv[1]) == "--replay-netplay"));
        if (netplay && fs::is_regular_file("game/game.toml", ec))
            profile = "game/game.toml";
        else if (netplay || (integrated_lobby && argc == 1))
            profile = development_profile(paths.root);
    }
    if (!profile.empty()) {
        std::ifstream input(profile, std::ios::binary);
        if (input) {
            const auto parsed = toml::parse(input);
            if (parsed) {
                const auto cart = parsed.table()["atomiswave"]["cart"];
                if (const auto dir = cart.value_exact<std::string>())
                    return (profile.parent_path() / *dir).parent_path() / "config.toml";
                // Match load_game_config's default cart (../local/rom) for
                // a minimal new-game profile with a companion manifest.
                if (!cart && profile.filename() == "game.toml" &&
                    !parsed.table().contains("disc") &&
                    fs::is_regular_file(profile.parent_path() / "cartridge.toml", ec))
                    return profile.parent_path() / ".." / "local" / "config.toml";
            }
        }
    }
    return fs::exists(paths.settings, ec) ? paths.settings : paths.data / "config.toml";
}

void start_logging(const Paths& paths, const char* game, int argc, char** argv, bool netplay_driver,
                   bool integrated_lobby) noexcept {
    try {
        const auto settings = logging_config(paths, argc, argv, netplay_driver, integrated_lobby);
        log::start(paths.logs, log::read_settings(settings), game);
    } catch (...) {
        // A diagnostic path failure must not prevent startup.
    }
}

bool log_enabled(unsigned module, unsigned level) noexcept {
    return module < static_cast<unsigned>(log::Module::Count) &&
           level >= static_cast<unsigned>(log::Level::Trace) &&
           level <= static_cast<unsigned>(log::Level::Error) &&
           log::enabled(static_cast<log::Module>(module), static_cast<log::Level>(level));
}

void log_emit(unsigned module, unsigned level, const char* text) noexcept {
    if (text && log_enabled(module, level))
        log::write(static_cast<log::Module>(module), static_cast<log::Level>(level), "%s", text);
}

}  // namespace dream::host
