#pragma once

#include <filesystem>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dream::i18n {

struct BuiltinRow {
    const char* key;
    const char* en;
    const char* zh_cn;
    const char* zh_tw;
};

struct LocaleInfo {
    std::string code;
    std::string name;
};

// Lightweight key-value internationalization catalog.
// Ships with built-in en (default), zh_CN, and zh_TW tables, and optionally loads external
// locales/*.toml files to override strings or add new languages without recompiling.
class Catalog {
public:
    Catalog();

    // Supply built-in translations before menu construction. Existing translations,
    // including any loaded from external locale files, take priority over defaults.
    void add_defaults(std::span<const BuiltinRow> rows);

    void load_directory(const std::filesystem::path& dir);
    bool load_file(const std::filesystem::path& path);

    bool set_language(std::string_view code);
    const std::string& language() const noexcept { return current_code_; }
    std::string_view language_name() const noexcept;
    const std::vector<LocaleInfo>& locales() const noexcept { return locales_; }
    void cycle_language(int delta);

    // Lookup order: active locale -> built-in "en" -> raw key.
    const char* tr(std::string_view key) const noexcept;

    // Replaces {0}, {1}, ... placeholders in tr(key).
    std::string format(std::string_view key, std::initializer_list<std::string_view> args) const;

    // Concatenates all translated strings across loaded locales for font glyph atlas building.
    std::string collect_glyph_text() const;

private:
    struct StringHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view sv) const noexcept {
            return std::hash<std::string_view>{}(sv);
        }
    };
    using Table = std::unordered_map<std::string, std::string, StringHash, std::equal_to<>>;

    Table& ensure_locale(std::string_view code, std::string_view name);

    std::vector<LocaleInfo> locales_;
    std::unordered_map<std::string, Table, StringHash, std::equal_to<>> tables_;
    std::string current_code_ = "en";
};

Catalog& global();

inline const char* tr(std::string_view key) noexcept {
    return global().tr(key);
}

inline std::string format(std::string_view key, std::initializer_list<std::string_view> args) {
    return global().format(key, args);
}

}  // namespace dream::i18n
