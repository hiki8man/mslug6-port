#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "dream/translator/config/game_config.h"

#include "doctest.h"

using dream::translator::GameConfig;
using dream::translator::load_game_config;
using dream::translator::parse_game_config;

namespace {
namespace fs = std::filesystem;

struct Project {
    fs::path dir = fs::temp_directory_path() /
                   ("aw-config-" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path config = dir / "game.toml";
    fs::path manifest = dir / "cartridge.toml";

    Project() { REQUIRE(fs::create_directory(dir)); }
    ~Project() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

const std::string kCompact = "[game]\nid = 'demo'\n";
const std::string kBoot = "[boot]\ntitle = 'Demo'\nentry = 0x8C010002\n";

const char* kSample = R"(
[game]
id = "crazytaxi"
title = "Crazy Taxi"
region = "USA"

[disc]
sha1_1st_read = "abc"

[binary]
path = "extracted/fs/1ST_READ.BIN"
load_address = 0x8C010000
link_address = 0x0C010000
entry = 0x8C010000

[[relocations]]
source = 0x0C010100
size = 0x3F00
dest = 0x8C004000
entry = 0x8C004000

[functions]
extra = [0x0C08538C, 0x0C170C1A]
exclude = [0x0C08F4EA]
symbols = "symbols.tsv"
sweep = false

[hle]
"0x0C080684" = "libc.bfslu"

[hooks]
"0x0C010000" = "boot"
)";
}  // namespace

TEST_CASE("game config: source and embedded cartridge profiles agree without a dump") {
    Project project;
    std::ofstream(project.config) << kCompact;
    std::ofstream(project.manifest) << "payload_size = 256\n" << kBoot;
    GameConfig c;
    std::string err;
    SUBCASE("the source file uses its sibling manifest") {
        REQUIRE_MESSAGE(load_game_config(project.config, c, err), err);
    }
    SUBCASE("the embedded profile never consults source files") {
        CHECK_FALSE(parse_game_config(kCompact, project.dir, c, err));
        std::ofstream(project.manifest) << "[invalid";
        REQUIRE_MESSAGE(parse_game_config(kCompact + kBoot, project.dir, c, err), err);
    }
    CHECK(c.title == "Demo");
    CHECK(c.region == "JP");
    CHECK(c.entry == 0x8C010002u);
    CHECK(c.load_address == c.entry);
    CHECK(c.link_address == c.entry);
    CHECK(c.binary_path == project.dir / "../local/extracted/demo_payload.bin");
    REQUIRE(c.atomiswave.has_value());
    CHECK(c.atomiswave->cart_dir == project.dir / "../local/rom");
    CHECK(c.atomiswave->flash_path == project.dir / "../local/nvram/aw_flash.bin");
}

TEST_CASE("game config: cartridge defaults preserve overrides and discovery data") {
    Project project;
    std::ofstream(project.manifest) << kBoot;
    std::ofstream(project.config) << kCompact << R"(
title = "My title"
region = "USA"
[binary]
path = "program.bin"
entry = 0x8C010002
load_address = 0x8C010000
link_address = 0x0C010000
[atomiswave]
cart = "chips"
flash = "volatile.bin"
[functions]
extra = [0x8C010012]
symbols = "symbols.tsv"
[[relocations]]
source = 0x0C010100
size = 0x40
dest = 0x8C004000
)";
    GameConfig c;
    std::string err;
    REQUIRE_MESSAGE(load_game_config(project.config, c, err), err);
    CHECK(c.title == "My title");
    CHECK(c.region == "USA");
    CHECK(c.entry == 0x8C010002u);
    CHECK(c.load_address == 0x8C010000u);
    CHECK(c.link_address == 0x0C010000u);
    CHECK(c.binary_path == project.dir / "program.bin");
    REQUIRE(c.atomiswave.has_value());
    CHECK(c.atomiswave->cart_dir == project.dir / "chips");
    CHECK(c.atomiswave->flash_path == project.dir / "volatile.bin");
    CHECK(c.extra_functions == std::vector<std::uint32_t>{0x8C010012u});
    CHECK(c.symbols == project.dir / "symbols.tsv");
    REQUIRE(c.relocations.size() == 1);
    CHECK(c.relocations.front().dest == 0x8C004000u);
}

TEST_CASE("game config: only generated cartridge metadata opts in to compact defaults") {
    Project project;
    GameConfig c;
    std::string err;
    std::ofstream(project.config) << kCompact;
    CHECK_FALSE(load_game_config(project.config, c, err));
    std::ofstream(project.manifest) << "payload_size = 256\n";
    CHECK_FALSE(load_game_config(project.config, c, err));
    std::ofstream(project.config) << kCompact << R"(
title = "Legacy"
[binary]
path = "payload.bin"
entry = 0x8C010002
load_address = 0x8C010000
[atomiswave]
cart = "chips"
)";
    REQUIRE_MESSAGE(load_game_config(project.config, c, err), err);
    CHECK(c.region.empty());
    REQUIRE(c.atomiswave.has_value());
    CHECK_FALSE(c.atomiswave->flash_path.has_value());
    std::ofstream(project.manifest) << kBoot;
    std::ofstream(project.config) << kSample;
    REQUIRE_MESSAGE(load_game_config(project.config, c, err), err);
    CHECK_FALSE(c.atomiswave.has_value());
}

TEST_CASE("game config: malformed cartridge metadata and overrides fail validation") {
    GameConfig c;
    std::string err;
    for (const auto* bad :
         {"[boot]\nentry = 0", "[boot]\ntitle = 'Missing PC'",
          "[boot]\ntitle = 'Demo'\nentry = true", "[boot]\ntitle = 'Demo'\nentry = 3",
          "[boot]\ntitle = 'Demo'\nentry = 0x100000000"}) {
        CAPTURE(bad);
        CHECK_FALSE(parse_game_config(kCompact + bad, {}, c, err));
        CHECK(err.find("boot.") != std::string::npos);
    }
    for (const auto* bad :
         {"binary = false", "atomiswave = 1", "binary.path = 0", "binary.entry = 0x8C010000",
          "binary.load_address = 2.0", "atomiswave.flash = false", "game.title = 1"}) {
        CAPTURE(bad);
        CHECK_FALSE(
            parse_game_config(std::string(bad) + "\ngame.id = 'demo'\n" + kBoot, {}, c, err));
    }
}

TEST_CASE("game config: the documented schema loads with resolved paths") {
    GameConfig c;
    std::string err;
    REQUIRE_MESSAGE(parse_game_config(kSample, "/games/crazytaxi", c, err), err);
    CHECK(c.id == "crazytaxi");
    CHECK(c.title == "Crazy Taxi");
    CHECK(c.region == "USA");
    CHECK(c.sha1_1st_read == "abc");
    CHECK(c.binary_path == std::filesystem::path("/games/crazytaxi/extracted/fs/1ST_READ.BIN"));
    CHECK(c.load_address == 0x8C010000u);
    CHECK(c.link_address == 0x0C010000u);
    CHECK(c.entry == 0x8C010000u);
    REQUIRE(c.relocations.size() == 1);
    CHECK(c.relocations[0].source == 0x0C010100u);
    CHECK(c.relocations[0].size == 0x3F00u);
    CHECK(c.relocations[0].dest == 0x8C004000u);
    CHECK(c.relocations[0].entries == std::vector<std::uint32_t>{0x8C004000u});
    CHECK(c.extra_functions == std::vector<std::uint32_t>{0x0C08538Cu, 0x0C170C1Au});
    CHECK(c.exclude == std::vector<std::uint32_t>{0x0C08F4EAu});
    REQUIRE(c.symbols.has_value());
    CHECK(*c.symbols == std::filesystem::path("/games/crazytaxi/symbols.tsv"));
    CHECK(c.pointers == true);
    CHECK(c.sweep == false);
    CHECK(c.hle.at(0x0C080684u) == "libc.bfslu");
    CHECK(c.hooks.at(0x0C010000u) == "boot");
}

TEST_CASE("game config: link address defaults to the load address") {
    GameConfig c;
    std::string err;
    REQUIRE(parse_game_config(R"(
[game]
id = "x"
title = "X"
[binary]
path = "1ST_READ.BIN"
load_address = 0x8C010000
entry = 0x8C010000
)",
                              ".", c, err));
    CHECK(c.link_address == 0x8C010000u);
    CHECK(c.relocations.empty());
    CHECK(!c.symbols.has_value());
}

TEST_CASE("game config: validation names the offending field") {
    GameConfig c;
    std::string err;
    CHECK(!parse_game_config("[game]\nid = \"x\"\ntitle = \"X\"\n", ".", c, err));
    CHECK(err.find("binary.path") != std::string::npos);
    CHECK(!parse_game_config(R"(
[game]
id = "x"
title = "X"
[binary]
path = "a"
load_address = 0x8C010000
link_address = 0x0C020000
entry = 0x8C010000
)",
                             ".", c, err));
    CHECK(err.find("alias the same RAM") != std::string::npos);
    CHECK(!parse_game_config(R"(
[game]
id = "bad id"
title = "X"
[binary]
path = "a"
load_address = 0x8C010000
entry = 0x8C010000
)",
                             ".", c, err));
    CHECK(err.find("game.id") != std::string::npos);
    CHECK(!parse_game_config("[game\n", ".", c, err));
    CHECK(err.find("TOML parse error") != std::string::npos);
}

TEST_CASE("game config: relocation overlay and no_fold flags default off and parse") {
    GameConfig c;
    std::string err;
    REQUIRE_MESSAGE(parse_game_config(kSample, "/games/crazytaxi", c, err), err);
    REQUIRE(c.relocations.size() == 1);
    CHECK_FALSE(c.relocations[0].no_fold);
    CHECK_FALSE(c.relocations[0].overlay);
    REQUIRE(parse_game_config(R"(
[game]
id = "x"
title = "X"
[binary]
path = "x.bin"
load_address = 0x8C010000
entry = 0x8C010000
[[relocations]]
source = 0x8C010D40
size = 0x20
dest = 0x8C00FA00
entries = [0x8C00FA00]
no_fold = true
overlay = true
[[relocations]]
source = 0x8C010D20
size = 0x10
dest = 0x8C00FA00
overlay = true
)",
                              ".", c, err));
    REQUIRE(c.relocations.size() == 2);
    CHECK(c.relocations[0].no_fold);
    CHECK(c.relocations[0].overlay);
    CHECK_FALSE(c.relocations[1].no_fold);
    CHECK(c.relocations[1].overlay);
}
