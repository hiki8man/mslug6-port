#include <chrono>
#include <fstream>
#include <string>

#include "doctest.h"
#include "host/startup.h"

namespace dream::host {
namespace {
namespace fs = std::filesystem;

struct Sandbox {
    fs::path root =
        fs::temp_directory_path() /
        ("aw-host-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Paths paths = Paths::portable(root / "build" / "game");

    Sandbox() { REQUIRE(fs::create_directories(paths.data)); }
    ~Sandbox() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

TEST_CASE("only standalone process commands bypass normal startup") {
    char app[] = "app", help[] = "-h", option[] = "--config", version[] = "--version";
    char* argv[] = {app, option, version, nullptr};
    CHECK(command(3, argv) == Command::Play);
    CHECK(command(1, argv) == Command::Play);
    argv[1] = version;
    CHECK(command(2, argv) == Command::Version);
    argv[1] = help;
    CHECK(command(2, argv) == Command::Help);
}

TEST_CASE("host log settings follow the selected profile without creating game data") {
    Sandbox temp;
    const auto& paths = temp.paths;
    char app[] = "app", config[] = "--config", empty[] = "";
    char* argv[] = {app, config, empty, nullptr};
    auto enabled = [&](int argc) {
        log::Session session;
        start_logging(paths, "sample", argc, argv, false, true);
        return log_enabled(unsigned(log::Module::Core), unsigned(log::Level::Info));
    };
    std::ofstream(paths.data / "config.toml") << "[logging]\nenabled = false\n";
    CHECK_FALSE(enabled(1));
    CHECK_FALSE(fs::exists(paths.logs));
    CHECK_FALSE(fs::exists(paths.settings));
    std::ofstream(paths.settings) << "[logging]\nenabled = true\n";
    CHECK(enabled(1));
    const auto source = temp.root / "game" / "game.toml";
    REQUIRE(fs::create_directories(source.parent_path()));
    std::ofstream(source) << "[atomiswave]\ncart = 'private/chips'\n";
    REQUIRE(fs::create_directories(source.parent_path() / "private"));
    std::ofstream(source.parent_path() / "private" / "config.toml")
        << "[logging]\nenabled = false\n";
    CHECK_FALSE(enabled(1));
    CHECK(enabled(3));  // An explicit empty --config selects portable data.

    std::ofstream(source) << "[game]\nid = 'sample'\n";
    CHECK(enabled(1));  // No manifest means no implicit cartridge location.
    std::ofstream(source.parent_path() / "cartridge.toml")
        << "[boot]\ntitle = 'Sample'\nentry = 0\n";
    REQUIRE(fs::create_directories(temp.root / "local"));
    std::ofstream(temp.root / "local" / "config.toml") << "[logging]\nenabled = false\n";
    CHECK_FALSE(enabled(1));
    CHECK(enabled(3));
    CHECK_FALSE(fs::exists(paths.nvram));
    CHECK_FALSE(fs::exists(paths.states));
    CHECK_FALSE(log_enabled(256, 1));
    CHECK_FALSE(log_enabled(0, 257));
}
}  // namespace
}  // namespace dream::host
