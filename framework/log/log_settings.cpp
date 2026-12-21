#include <fstream>
#include <string_view>
#include <toml.hpp>

#include "dream/log_settings.h"

namespace dream::log {

std::optional<Settings> read_settings_if_present(const std::filesystem::path& path) noexcept try {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return std::nullopt;
    const auto parsed = toml::parse(in);
    if (!parsed)
        return std::nullopt;
    const auto table = parsed.table()["logging"];
    if (!table.is_table())
        return std::nullopt;

    Settings settings;
    settings.enabled = table["enabled"].value_exact<bool>().value_or(settings.enabled);
    // Opt in only with a literal boolean. Do not coerce integers or strings into consent.
    settings.crash_dump = table["crash_dump"].value_exact<bool>().value_or(false);
    if (const auto text = table["level"].value_exact<std::string_view>()) {
        if (const auto level = parse_level(*text); level != Level::Inherit)
            settings.level = level;
    }
    if (const auto* modules = table["modules"].as_table()) {
        for (const auto& [key, value] : *modules) {
            const auto module = parse_module(key.str());
            if (module == Module::Count)
                continue;
            if (const auto text = value.value_exact<std::string_view>())
                settings.modules[static_cast<std::size_t>(module)] = parse_level(*text);
        }
    }
    return settings;
} catch (...) {
    // A diagnostic preference must never prevent the game from starting.
    return std::nullopt;
}

void write_settings(std::ostream& out, const Settings& settings) {
    out << "[logging]\n"
        << "enabled = " << (settings.enabled ? "true" : "false") << "\n"
        << "level = \"" << name(settings.level) << "\"\n"
        << "crash_dump = " << (settings.crash_dump ? "true" : "false") << "\n\n";
    bool wrote_header = false;
    for (std::size_t i = 0; i < settings.modules.size(); ++i) {
        const auto level = settings.modules[i];
        if (level == Level::Inherit)
            continue;
        if (!wrote_header) {
            out << "[logging.modules]\n";
            wrote_header = true;
        }
        out << name(static_cast<Module>(i)) << " = \"" << name(level) << "\"\n";
    }
    if (wrote_header)
        out << '\n';
}

}  // namespace dream::log
