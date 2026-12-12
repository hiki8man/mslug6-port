#include <filesystem>
#include <fstream>
#include <string>

#include "dream/runtime/i18n.h"

#include <doctest.h>

TEST_CASE("i18n: defaults to English and switches across built-in locales") {
    dream::i18n::Catalog cat;
    CHECK(cat.language() == "en");
    CHECK(cat.language_name() == "English");
    CHECK(std::string(cat.tr("menu.sys_input")) == "System Input");
    CHECK(cat.format("combo.slot", {"2"}) == "Combo 2");

    REQUIRE(cat.set_language("zh_cn"));
    CHECK(cat.language() == "zh_CN");
    CHECK(std::string(cat.tr("menu.sys_input")) == "系统按键设置");
    CHECK(cat.format("rom.err_bad_crc", {"chip.bin", "11111111", "22222222"}) ==
          "chip.bin CRC32 不匹配（实测 11111111，期望 22222222）");

    REQUIRE(cat.set_language("zh_TW"));
    CHECK(cat.language() == "zh_TW");
    CHECK(std::string(cat.tr("menu.sys_input")) == "系統按鍵設定");

    cat.cycle_language(1);
    CHECK(cat.language() == "en");
    cat.cycle_language(-1);
    CHECK(cat.language() == "zh_TW");
}

TEST_CASE("i18n: game defaults extend the built-in locales without changing user choices") {
    dream::i18n::Catalog cat;
    REQUIRE(cat.set_language("zh_CN"));
    constexpr dream::i18n::BuiltinRow labels[]{
        {"game.score", "Score {0}", "积分 {0}", "積分 {0}"},
        {"ui.back", "Ignored", "Ignored", "Ignored"},
    };
    cat.add_defaults(labels);
    CHECK(cat.language() == "zh_CN");
    CHECK(cat.locales().size() == 3);
    CHECK(cat.format("game.score", {"42"}) == "积分 42");
    CHECK(std::string(cat.tr("ui.back")) == "返回上一级");
    CHECK(cat.collect_glyph_text().find("積分") != std::string::npos);
    REQUIRE(cat.set_language("zh_TW"));
    CHECK(cat.format("game.score", {"42"}) == "積分 42");
    REQUIRE(cat.set_language("en"));
    CHECK(cat.format("game.score", {"42"}) == "Score 42");
}

TEST_CASE("i18n: external TOML file adds a new locale and falls back to en for missing keys") {
    namespace fs = std::filesystem;
    const fs::path tmp = fs::temp_directory_path() / "dream-i18n-test.toml";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out << "[meta]\n"
            << "code = \"ja\"\n"
            << "name = \"日本語\"\n\n"
            << "[strings]\n"
            << "\"menu.sys_input\" = \"システム入力\"\n";
    }

    dream::i18n::Catalog cat;
    constexpr dream::i18n::BuiltinRow labels[]{{"game.score", "Score", "积分", "積分"}};
    cat.add_defaults(labels);
    REQUIRE(cat.load_file(tmp));
    REQUIRE(cat.set_language("ja"));
    CHECK(cat.language_name() == "日本語");
    CHECK(std::string(cat.tr("menu.sys_input")) == "システム入力");
    CHECK(std::string(cat.tr("game.score")) == "Score");
    // Missing key falls back to built-in English.
    CHECK(std::string(cat.tr("menu.game_input")) == "Game Input");

    std::error_code ec;
    fs::remove(tmp, ec);
}
