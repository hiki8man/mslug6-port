#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "dream/translator/config/candidates.h"

#include "boot/boot_diagnostics.h"
#include "boot/boot_profile.h"
#include "boot/discovery.h"
#include "boot/fallback_report.h"
#include "doctest.h"

namespace {
namespace fs = std::filesystem;
namespace diag = dream::translator::diagnostics;
constexpr std::uint32_t base = 0x8C010000u;

std::string text(const fs::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

struct Board {
    fs::path root = fs::temp_directory_path() /
                    ("aw-fallback-" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    dream::boot::BootProfile profile;
    dream::System sys;
    std::vector<char> image = std::vector<char>(512);

    Board() {
        REQUIRE(fs::create_directory(root));
        profile.config.id = "probe";
        profile.config.entry = profile.config.load_address = 0x0C010000u;
        profile.config.link_address = base;
        profile.settings_path = root / "config.toml";
        sys.install();
        sys.memory.write16(base + 4, 0x000Bu);  // rts
        sys.memory.write16(base + 6, 0x7001u);  // add #1,r0
        std::memcpy(image.data(), sys.memory.ram() + 0x10000, image.size());
    }
    ~Board() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    std::vector<fs::path> runs() const {
        std::vector<fs::path> paths;
        for (const auto& file : fs::recursive_directory_iterator(root))
            if (file.path().filename() == "fallback.csv")
                paths.push_back(file.path().parent_path());
        return paths;
    }
};

TEST_CASE("fallback: alias misses charge actual work and preserve the development observer") {
    Board b;
    auto& sys = b.sys;
    int calls = 0, completions = 0;
    sys.on_translation_miss = [&](auto, auto, bool) { ++calls; };
    sys.on_fallback_complete = [&](auto, bool, auto) { ++completions; };
    {
        dream::boot::FallbackReport report;
        report.attach(sys, b.profile, b.image);
        for (auto pc : {0x0C010004u, 0xAC010004u, 0x0C010004u}) {
            sys.ctx.pc = base + 8;
            sys.ctx.pr = base + 12;
            dream::sh4::call_indirect(sys.ctx, sys.memory, pc);
        }
        sys.on_translation_miss(base + 6, base, true);
        CHECK(b.runs().empty());
    }
    REQUIRE(sys.on_translation_miss);
    REQUIRE(sys.on_fallback_complete);
    CHECK(calls == 4);
    CHECK(completions == 3);
    CHECK(sys.ctx.r[0] == 3);
    CHECK(sys.interpreted_instructions == 6);
    const auto paths = b.runs();
    REQUIRE(paths.size() == 1);
    const auto csv = text(paths[0] / "fallback.csv");
    CHECK(csv.find("call,0xc010004,0x8c010004,0x8c010008,0x8c010008,2,2,4,candidate") !=
          std::string::npos);
    CHECK(csv.find("resume,0x8c010006,") != std::string::npos);
    std::vector<std::uint32_t> seeds{base};
    std::string error;
    const std::vector<std::uint8_t> image(b.image.begin(), b.image.end());
    REQUIRE_MESSAGE(diag::append_candidates(paths[0] / "candidates.toml", b.profile.config, image,
                                            seeds, error),
                    error);
    CHECK(seeds == std::vector<std::uint32_t>{base, base + 4});
    CHECK_FALSE(fs::exists(b.profile.settings_path));
}

TEST_CASE("fallback: an alias mismatch survives restoration of the original bytes") {
    Board b;
    {
        dream::boot::FallbackReport report;
        report.attach(b.sys, b.profile, b.image);
        b.sys.on_translation_miss(base + 4, base, false);
        b.sys.memory.write16(base + 4, 0x0009);
        b.sys.on_translation_miss(0x0C010004u, base, true);
        b.sys.memory.write16(base + 4, 0x000B);
        b.sys.on_translation_miss(0xAC010004u, base, false);
        b.sys.on_translation_miss(base + 16, base, false);
    }
    const auto paths = b.runs();
    REQUIRE(paths.size() == 1);
    const auto entries = text(paths[0] / "candidates.toml");
    CHECK(entries.find("0x8c010004") == std::string::npos);
    CHECK(entries.find("0x8c010010") != std::string::npos);
}

TEST_CASE("fallback: changed code invalidates every alias and only calls can seed") {
    Board b;
    b.profile.config.extra_functions = {0x0C010020u};
    b.profile.config.exclude = {base + 36};
    auto& overlay = b.profile.config.relocations.emplace_back();
    overlay.dest = 0x0C010028u;
    overlay.size = 8;
    {
        dream::boot::FallbackReport report;
        report.attach(b.sys, b.profile, b.image, true);
        auto& miss = b.sys.on_translation_miss;
        miss(base + 4, base, false);
        b.sys.memory.write16(base + 4, 0x0009);
        miss(0x0C010004u, base, false);
        miss(base + 16, base, true);
        for (auto pc : {base, base + 32, base + 36, base + 44, base + 512, base + 7, 0xEC010040u})
            miss(pc, base, false);
    }
    const auto paths = b.runs();
    REQUIRE(paths.size() == 1);
    const auto csv = text(paths[0] / "fallback.csv");
    CHECK(csv.find("mode=netplay") != std::string::npos);
    CHECK(csv.find(",changed") != std::string::npos);
    CHECK(csv.find(",outside_or_invalid") != std::string::npos);
    CHECK(csv.find(",continuation") != std::string::npos);
    CHECK_FALSE(fs::exists(paths[0] / "candidates.toml"));
}

TEST_CASE("fallback: a truncated observation cannot produce candidates") {
    Board b;
    {
        dream::boot::FallbackReport report;
        report.attach(b.sys, b.profile, b.image);
        b.sys.on_translation_miss(base + 4, base, false);
        for (std::uint32_t i = 0; i < diag::max_records; ++i)
            b.sys.on_translation_miss(base + 512 + 2 * i, base, false);
    }
    const auto paths = b.runs();
    REQUIRE(paths.size() == 1);
    CHECK(text(paths[0] / "fallback.csv").find("dropped=1") != std::string::npos);
    CHECK_FALSE(fs::exists(paths[0] / "candidates.toml"));
}

TEST_CASE("fallback: a continuation cannot seed --suggest-config or inflate call counts") {
    Board b;
    auto& sys = b.sys;
    constexpr auto tail = 0x8FFFFFFEu;
    sys.memory.write16(tail, 0x000Bu);  // rts with a delay slot outside main RAM
    CHECK_THROWS_AS(sys.on_resume(sys.ctx, sys.memory, tail), dream::UntranslatedCall);
    CHECK(dream::boot::suggest_entries(sys, tail - 14, 16, {}).empty());
    CHECK_THROWS_AS(sys.on_untranslated(sys.ctx, sys.memory, tail), dream::UntranslatedCall);
    CHECK(sys.untranslated.total() == 2);
    REQUIRE(sys.untranslated.records().size() == 2);
    const auto toml = dream::boot::suggest_entries(sys, tail - 14, 16, {});
    CHECK(toml.find("extra = [0x8FFFFFFE]  # called 1 time\n") != std::string::npos);
    CHECK(dream::boot::suggest_entries(sys, tail - 14, 15, {}).empty());
}

TEST_CASE("fallback: relocation matching stays within the remaining main RAM") {
    Board b;
    const auto ram = std::span(b.sys.memory.ram(), dream::mem::DcMemory::kRamSize);
    std::memcpy(ram.last(64).data(), b.image.data(), 64);
    CHECK(dream::boot::match_image(b.image, ram.last(2)).length == 0);
    CHECK(dream::boot::match_image(b.image, ram.last(31)).length == 0);
    CHECK(dream::boot::match_image(b.image, ram.last(32)).length == 32);
    CHECK(dream::boot::match_image(b.image, ram.last(64)).length == 64);
}

TEST_CASE("fallback: no misses produce no files and repeated sessions keep separate reports") {
    Board b;
    {
        dream::boot::FallbackReport report;
        report.attach(b.sys, b.profile, b.image);
    }
    CHECK(fs::is_empty(b.root));
    for (int i = 0; i < 3; ++i) {
        if (i == 2)
            b.image.back() = 1;
        dream::boot::FallbackReport report;
        report.attach(b.sys, b.profile, b.image, true);
        b.sys.on_translation_miss(base + 4, base, false);
    }
    const auto paths = b.runs();
    REQUIRE(paths.size() == 3);
    CHECK(std::distance(fs::directory_iterator(b.root / "discovery"), fs::directory_iterator{}) ==
          2);
}

TEST_CASE("fallback: import requires the correct payload and validates before adding any seeds") {
    Board b;
    const auto path = b.root / "manual.toml";
    auto& cfg = b.profile.config;
    std::vector<std::uint8_t> image(b.image.begin(), b.image.end());
    const auto header =
        diag::candidate_header(cfg, image.size(), diag::fingerprint(image.data(), image.size()));
    std::vector<std::uint32_t> seeds{base};
    std::string error;
    for (const auto* eol : {"\n", "\r\n"}) {
        std::ofstream(path, std::ios::binary) << header << eol << "# reviewed" << eol
                                             << "[functions]" << eol << "extra = [0x8c010004]" << eol;
        auto copy = seeds;
        REQUIRE_MESSAGE(diag::append_candidates(path, cfg, image, copy, error), error);
        CHECK(copy == std::vector<std::uint32_t>{base, base + 4});
    }
    for (const auto* value : {"0x8c010005", "0x8c010200", "0x0c010004", "0x8c010000", "0x18c010040",
                              "true", "-1", "2.5"}) {
        std::ofstream(path) << header << "\n[functions]\nextra = [0x8c010004," << value << "]\n";
        CHECK_FALSE(diag::append_candidates(path, cfg, image, seeds, error));
    }
    std::ofstream(path) << header << "\n[functions]\nextra = [0x8c010004]\n";
    image.back() ^= 1;
    CHECK_FALSE(diag::append_candidates(path, cfg, image, seeds, error));
    image.back() ^= 1;
    cfg.id = "other";
    CHECK_FALSE(diag::append_candidates(path, cfg, image, seeds, error));
    CHECK(seeds == std::vector<std::uint32_t>{base});
}
}  // namespace
