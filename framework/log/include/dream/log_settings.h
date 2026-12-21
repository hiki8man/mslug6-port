#pragma once

#include <filesystem>
#include <iosfwd>
#include <optional>

#include "dream/log.h"

namespace dream::log {

// A missing section uses the compiled defaults without adding a table to existing user files.
std::optional<Settings> read_settings_if_present(const std::filesystem::path& path) noexcept;
inline Settings read_settings(const std::filesystem::path& path) noexcept {
    return read_settings_if_present(path).value_or(Settings{});
}
void write_settings(std::ostream& out, const Settings& settings);

}  // namespace dream::log
