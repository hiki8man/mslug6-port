#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "dream/runtime/system.h"

#include "doctest.h"
#include "session/boot_profile.h"
#include "session/miss_log.h"

namespace {
namespace fs = std::filesystem;
using dream::boot::TranslationMissLog;

struct Board {
    fs::path root = fs::temp_directory_path() /
                    ("aw-misses-" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::path path = root / "logs" / "miss_func.tsv";
    dream::boot::BootProfile profile;
    dream::System sys;
    std::vector<char> image = std::vector<char>(64);
    Board() {
        profile.config.id = "probe";
        profile.config.link_address = 0x8C010000u;
        profile.settings_path = root / "config.toml";
        sys.memory.write16(0x8C010004u, 0x000bu);  // rts
        sys.memory.write16(0x8C010006u, 0x7001u);  // add #1, r0
    }
    ~Board() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    std::string text() const {
        std::ifstream in(path, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    }
};

TEST_CASE("miss log: no disk I/O on a clean boot and preserve the previous hook") {
    Board b;
    unsigned seen = 0;
    b.sys.on_translation_miss = [&](auto, auto, bool) { ++seen; };
    {
        TranslationMissLog log(b.sys, b.profile, b.image);
    }
    CHECK_FALSE(fs::exists(b.root));
    {
        TranslationMissLog log(b.sys, b.profile, b.image);
        auto& sys = b.sys;
        sys.install();
        sys.ctx.pc = 0x8C010008u;
        sys.ctx.pr = 0x8C01000cu;
#ifdef DREAM_RUNTIME_INTERPRETER
        sys.on_untranslated(sys.ctx, sys.memory, 0x0C010004u);
        CHECK(sys.ctx.r[0] == 1);
#else
        CHECK_THROWS_AS(sys.on_untranslated(sys.ctx, sys.memory, 0x0C010004u),
                        dream::UntranslatedCall);
#endif
        CHECK(b.text().find("call\t0x0c010004\t0x8c010004\t0x8c010008\t1\n") != std::string::npos);
        sys.on_translation_miss(0x0C010004u, 42, false);
#ifdef DREAM_RUNTIME_INTERPRETER
        sys.on_translation_miss(0x0C010004u, 0, true);
#else
        CHECK_THROWS_AS(sys.on_resume(sys.ctx, sys.memory, 0x0C010004u), dream::UntranslatedCall);
#endif
        CHECK(b.text().find("resume\t0x0c010004\t0x8c010004") != std::string::npos);
    }
    b.sys.on_translation_miss(1, 0, false);
    CHECK(seen == 4);
    CHECK(b.text().find("call\t0x0c010004\t0x8c010004\t0x8c010008\t2\n") != std::string::npos);
    CHECK(b.text().find("config.toml") == std::string::npos);
}

TEST_CASE("miss log: a previous interrupted write cannot block later diagnostics") {
    Board b;
    fs::create_directories(b.path.parent_path());
    auto stale = b.path;
    stale += ".tmp";
    std::ofstream(stale) << "stale";
    TranslationMissLog log(b.sys, b.profile, b.image);
    b.sys.on_translation_miss(0x8c010004u, 0, false);
    CHECK(b.text().find("call\t0x8c010004") != std::string::npos);
    CHECK(fs::file_size(stale) == 5);
}

TEST_CASE("miss log: independent writers accumulate deltas against the newest file") {
    Board b;
    auto write = [&b]() {
        dream::System sys;
        TranslationMissLog log(sys, b.profile, b.image);
        for (unsigned i = 0; i < 1000; ++i) sys.on_translation_miss(0xac010004u, 0, false);
    };
    for (int i = 0; i < 2; ++i) {
        std::thread peer(write);
        write();
        peer.join();
    }
    CHECK(b.text().find("call\t0xac010004\t0x8c010004\t0x00000000\t4000\n") != std::string::npos);
    auto original = b.text();
    b.image[0] = 1;
    write();
    b.profile.config.extra_functions.push_back(0x8c010004u);
    write();
    b.profile.config.id = "second";
    write();
    auto all = b.text();
    CHECK(all.starts_with(original));
    CHECK(all.find("# game=second program=") != std::string::npos);
    CHECK(std::count(all.begin(), all.end(), '#') == 4);
    CHECK_FALSE(fs::exists(b.profile.settings_path));
}

TEST_CASE("miss log: unavailable storage and foreign content are nonfatal") {
    Board b;
    fs::create_directories(b.root);
    std::ofstream(b.root / "logs") << "unavailable";
    {
        TranslationMissLog log(b.sys, b.profile, b.image);
        CHECK_NOTHROW(b.sys.on_translation_miss(2, 4, true));
    }
    fs::remove(b.root / "logs");
    fs::create_directory(b.root / "logs");
    std::ofstream(b.path) << "keep";
    {
        TranslationMissLog log(b.sys, b.profile, b.image);
        b.sys.on_translation_miss(2, 4, true);
    }
    CHECK(b.text() == "keep");
}

}  // namespace
