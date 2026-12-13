#include <algorithm>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <toml.hpp>

#include "patch.h"

namespace dream::boot {

namespace {

bool read_config(const std::filesystem::path& path, PatchSettings& settings, std::string& error,
                 bool require_patches_table) {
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
        const auto enabled = value.value_exact<bool>();
        if (!enabled) {
            error = prefix + std::string(key.str()) + " must be true or false";
            return false;
        }
        settings.emplace(key.str(), *enabled);
    }
    return true;
}

}  // namespace

Patches::Patches(std::span<const PatchFactory> factories) {
    patches_.reserve(factories.size());
    for (const auto create : factories) {
        auto& patch = patches_.emplace_back(create());
        if (patch->menu().live)
            live_patches_.emplace_back(patch.get(), std::nullopt);
    }
}

Patches::~Patches() = default;

bool Patches::configure(const std::filesystem::path& settings_path,
                        const std::filesystem::path& profile_dir, const PatchOptions& options,
                        std::string& error) {
    if (patches_.empty())
        return true;

    PatchSettings settings;
    const auto legacy = profile_dir / "patches.toml";
    std::error_code ec;
    if (std::filesystem::exists(settings_path, ec)) {
        if (!read_config(settings_path, settings, error, false))
            return false;
    } else if (!read_config(legacy, settings, error, true)) {
        return false;
    }

    std::string status;
    for (auto& patch : patches_) {
        const auto& menu = patch->menu();
        const bool requested = menu.configured_value(settings).value_or(menu.enabled_by_default);
        const bool enabled = patch->configure(requested, options);
        status += ' ';
        status += patch->key();
        status += enabled ? "=on" : "=off";
    }
    std::printf("%.*s patches:%s\n", static_cast<int>(options.game_id.size()),
                options.game_id.data(), status.c_str());
    return true;
}

std::vector<PatchMenuEntry> Patches::menu_entries() const {
    std::vector<PatchMenuEntry> entries;
    entries.reserve(patches_.size());
    for (const auto& patch : patches_) entries.push_back(patch->menu());
    return entries;
}

bool Patches::requires_full_height() const {
    return std::ranges::any_of(patches_,
                               [](const auto& patch) { return patch->requires_full_height(); });
}

void Patches::request_live_change(std::string_view key, bool enabled) {
    for (const auto& [patch, last] : live_patches_) {
        if (patch->key() == key) {
            patch->request_live_change(enabled);
            return;
        }
    }
}

void Patches::sync_live_values(System& sys,
                               const std::function<void(std::string_view, bool)>& changed) {
    for (auto& [patch, last] : live_patches_) {
        const auto value = patch->live_value(sys);
        if (value && value != last) {
            last = value;
            changed(patch->key(), *value);
        }
    }
}

void Patches::on_machine_ready(System& sys, aw::Machine* atomiswave) {
    for (auto& patch : patches_) patch->on_machine_ready(sys, atomiswave);
}

void Patches::capture(Checkpoint& slot) {
    for (auto& patch : patches_) patch->capture(slot);
}

void Patches::on_guest_vblank(System& sys) {
    for (auto& patch : patches_) patch->on_guest_vblank(sys);
}

void Patches::on_window_vblank(System& sys, const aica::Aica* aica) {
    for (auto& patch : patches_) patch->on_window_vblank(sys, aica);
}

void Patches::on_display_render(std::uint64_t frame) {
    for (auto& patch : patches_) patch->on_display_render(frame);
}

void Patches::on_texture_decoded(const render::TextureInfo& texture, std::uint64_t content_hash,
                                 std::span<std::uint32_t> pixels) const {
    for (const auto& patch : patches_) patch->on_texture_decoded(texture, content_hash, pixels);
}

std::vector<RenderBackgroundPatch> Patches::capture_render_background(System& sys) const {
    std::vector<RenderBackgroundPatch> captured;
    for (const auto& patch : patches_) {
        if (const auto state = patch->capture_render_background(sys))
            captured.push_back({patch.get(), *state});
    }
    return captured;
}

void Patches::on_render_background(std::span<const RenderBackgroundPatch> captured,
                                   render::Frame& frame, const render::Polygon& background,
                                   const TextureHash& texture_hash, bool show_overscan) {
    for (const auto& [patch, state] : captured)
        patch->on_render_background(state, frame, background, texture_hash, show_overscan);
}

void Patches::on_run_stopped(System& sys) {
    for (auto& patch : patches_) patch->on_run_stopped(sys);
}

}  // namespace dream::boot
