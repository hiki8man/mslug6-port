#include "dream/runtime/patch_menu.h"

#include <fstream>
#include <sstream>
#include <toml.hpp>

namespace dream {

bool read_patch_settings(const std::filesystem::path& path, PatchSettings& settings,
                         std::string& error, bool require_patches_table) {
    const auto utf8_path = path.u8string();
    const auto prefix = std::string(utf8_path.begin(), utf8_path.end()) + ": ";
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (ec) {
        error = prefix + ec.message();
        return false;
    }
    if (!exists)
        return true;

    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = prefix + "cannot open patch configuration";
        return false;
    }
    const auto parsed = toml::parse(in);
    if (!parsed) {
        std::ostringstream message;
        message << prefix << parsed.error().description() << " at line "
                << parsed.error().source().begin.line;
        error = message.str();
        return false;
    }
    const auto* table = parsed.table()["patches"].as_table();
    if (!table) {
        if (!require_patches_table)
            return true;
        error = prefix + "expected a [patches] table";
        return false;
    }
    for (const auto& [key, value] : *table) {
        if (const auto flag = value.value_exact<bool>()) {
            settings.emplace(key.str(), *flag);
        } else if (const auto number = value.value_exact<std::int64_t>()) {
            settings.emplace(key.str(), *number);
        } else {
            error = prefix + std::string(key.str()) + " must be a boolean or integer";
            return false;
        }
    }
    return true;
}

std::optional<int> PatchMenuEntry::configured_value(const PatchSettings& settings) const {
    if (const auto it = settings.find(key); it != settings.end()) {
        if (option.kind == MenuOption::Kind::Bool) {
            if (const auto* flag = std::get_if<bool>(&it->second))
                return *flag;
        } else if (const auto* value = std::get_if<std::int64_t>(&it->second);
                   value && option.accepts(*value)) {
            return static_cast<int>(*value);
        }
        return std::nullopt;
    }

    // Old switches were combined into one. Any explicit false takes precedence.
    bool found = false;
    for (const auto legacy : legacy_keys) {
        if (const auto it = settings.find(legacy); it != settings.end()) {
            const auto* flag = std::get_if<bool>(&it->second);
            if (!flag || option.kind != MenuOption::Kind::Bool)
                return std::nullopt;
            if (!*flag)
                return 0;
            found = true;
        }
    }
    return found ? 1 : option.default_value;
}

}  // namespace dream
