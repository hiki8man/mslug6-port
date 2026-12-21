#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "dream/log_settings.h"

#include "doctest.h"

namespace dream::log {
namespace {

struct SettingsFile {
    std::filesystem::path path =
        std::filesystem::temp_directory_path() /
        ("dream-log-settings-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".toml");

    ~SettingsFile() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
};

TEST_CASE("logging defaults to info and never infers consent to a crash dump") {
    SettingsFile file;
    SUBCASE("missing file") {}
    SUBCASE("old configuration") {
        std::ofstream(file.path) << "[audio]\nmaster = 20\ncrash_dump = true\n";
    }
    SUBCASE("invalid types and names") {
        std::ofstream(file.path)
            << "[logging]\nenabled = 0\nlevel = 'verbose'\ncrash_dump = 'true'\n"
               "[logging.modules]\naudio = 9\nvideo = 'bad'\nother = 'debug'\n";
    }
    SUBCASE("numeric flag") {
        std::ofstream(file.path) << "[logging]\ncrash_dump = 1\n";
    }
    SUBCASE("malformed TOML") {
        std::ofstream(file.path) << "[logging]\ncrash_dump = true\n[broken\n";
    }
    const auto settings = read_settings(file.path);
    CHECK(settings.enabled);
    CHECK_FALSE(settings.crash_dump);
    CHECK(settings.level == Level::Info);
    for (const auto level : settings.modules) CHECK(level == Level::Inherit);
}

TEST_CASE("logging settings preserve only explicit overrides across saves") {
    SettingsFile file;
    std::ofstream(file.path) << "[logging]\nlevel = 'error'\ncrash_dump = true # explicit opt-in\n"
                                "[logging.modules]\nrollback = 'trace'\naudio = 'info'\n";
    const auto before = read_settings(file.path);
    CHECK(before.crash_dump);
    CHECK(before.level == Level::Error);
    CHECK(before.modules[static_cast<std::size_t>(Module::Rollback)] == Level::Trace);
    CHECK(before.modules[static_cast<std::size_t>(Module::Audio)] == Level::Info);
    std::ostringstream out;
    write_settings(out, before);
    CHECK(out.str().find("video =") == std::string::npos);
    std::ofstream(file.path) << out.str();
    const auto after = read_settings(file.path);
    CHECK(after.crash_dump);
    CHECK(after.level == before.level);
    CHECK(after.modules == before.modules);
}

}  // namespace
}  // namespace dream::log
