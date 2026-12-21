#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "boot/discovery_log.h"
#include "doctest.h"

namespace {
namespace fs = std::filesystem;

struct Scratch {
    fs::path dir = fs::temp_directory_path() /
                   ("dream-discovery-" +
                    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

    Scratch() { REQUIRE(fs::create_directory(dir)); }
    ~Scratch() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
};

std::string read_text(const fs::path& file) {
    std::ifstream in(file);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

TEST_CASE("discovery: a missing SH-4 call runs from RAM and writes a reusable link address") {
    using namespace dream;
    Scratch temp;
    boot::GameProfile game{};
    game.id = "probe";
    boot::BootProfile profile;
    profile.settings_path = temp.dir / "config.toml";
    profile.config.link_address = 0x8C010000u;
    System sys;
    sys.install();
    constexpr auto target = 0x8C010080u;
    sys.memory.write16(target, 0x000Bu);      // rts
    sys.memory.write16(target + 2, 0x7001u);  // add #1,r0 in the delay slot
    {
        boot::DiscoveryLog discovery;
        discovery.attach(sys, game, profile, 256, 0);
        REQUIRE(sys.on_translation_miss != nullptr);
        for (auto entry : {0x0C010080u, target}) {
            sys.ctx.pc = 0x8C010004u;
            sys.ctx.pr = 0x8C010008u;
            sh4::call_indirect(sys.ctx, sys.memory, entry);
        }
        CHECK(sys.ctx.r[0] == 2);
        // A continuation inside the same image belongs in the log only.
        sys.on_translation_miss(target + 2, sys.ctx.pc, true);
    }
    CHECK(sys.on_translation_miss == nullptr);
    const fs::directory_iterator run(temp.dir / "discovery");
    REQUIRE(run != fs::directory_iterator{});
    const auto dir = run->path();
    const auto log = read_text(dir / "missing_functions.log");
    CHECK(log.find("call target=0x0C010080 from=0x8C010004") != std::string::npos);
    CHECK(log.find("resume target=0x8C010082") != std::string::npos);
    CHECK(log.find("unique=2 candidates=1 interpreted_instructions=4") != std::string::npos);
    const auto seeds = read_text(dir / "missing_functions.toml");
    CHECK(seeds.find("extra = [\n    0x8C010080,\n]") != std::string::npos);
}
}  // namespace
