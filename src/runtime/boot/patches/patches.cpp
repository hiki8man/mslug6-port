#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <toml.hpp>

#include "patch.h"

namespace dream::boot {

std::unique_ptr<Patch> make_blood_violence_patch();
std::unique_ptr<Patch> make_maximum_brightness_patch();
std::unique_ptr<Patch> make_remove_letterbox_patch();
std::unique_ptr<Patch> make_debug_menu_patch();
std::unique_ptr<Patch> make_native_overrides_patch();
std::unique_ptr<Patch> make_fast_cart_dma_patch();
std::unique_ptr<Patch> make_idle_skip_patch();
std::unique_ptr<Patch> make_section_112_patch();

namespace {

constexpr std::array kPatchFactories = {
    make_blood_violence_patch, make_maximum_brightness_patch, make_remove_letterbox_patch,
    make_debug_menu_patch,     make_native_overrides_patch,   make_fast_cart_dma_patch,
    make_idle_skip_patch,      make_section_112_patch,
};

using PatchSettings = std::map<std::string, bool, std::less<>>;

bool read_config(const std::filesystem::path& path,
                 const std::vector<std::unique_ptr<Patch>>& patches, PatchSettings& settings,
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
        const auto enabled = value.value_exact<bool>();
        if (!enabled) {
            error = prefix + std::string(key.str()) + " must be true or false";
            return false;
        }
        const bool registered = std::ranges::any_of(
            patches, [&](const auto& patch) { return patch->key() == key.str(); });
        if (!registered)
            continue;
        settings.emplace(key.str(), *enabled);
    }
    return true;
}

}  // namespace

Patches::Patches() {
    patches_.reserve(kPatchFactories.size());
    for (const auto create : kPatchFactories) patches_.push_back(create());
}

Patches::~Patches() = default;

bool Patches::configure(const std::filesystem::path& game_config, const PatchOptions& options,
                        std::string& error) {
    const bool has_patch_config = options.game_id == "mslug6" && options.atomiswave;
    PatchSettings settings;
    if (has_patch_config) {
        const auto dir = game_config.parent_path();
        const auto unified = dir / "config.toml";
        const auto legacy = dir / "patches.toml";
        std::error_code ec;
        if (std::filesystem::exists(unified, ec)) {
            if (!read_config(unified, patches_, settings, error, false))
                return false;
        } else if (!read_config(legacy, patches_, settings, error, true)) {
            return false;
        }
    }

    enabled_keys_.clear();
    std::string status;
    for (auto& patch : patches_) {
        const auto setting = settings.find(patch->key());
        const bool requested =
            setting == settings.end() ? patch->enabled_by_default() : setting->second;
        const bool enabled = patch->configure(requested, options);
        if (enabled)
            enabled_keys_.emplace_back(patch->key());
        if (has_patch_config) {
            status += ' ';
            status += patch->key();
            status += enabled ? "=on" : "=off";
        }
    }
    if (has_patch_config)
        std::printf("mslug6 patches:%s\n", status.c_str());
    return true;
}

bool Patches::is_enabled(std::string_view key) const noexcept {
    return std::ranges::any_of(enabled_keys_, [key](const std::string& k) { return k == key; });
}

void Patches::on_machine_ready(System& sys, aw::Machine* atomiswave) {
    for (auto& patch : patches_) patch->on_machine_ready(sys, atomiswave);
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

void Patches::on_run_stopped(std::uint64_t frame) {
    for (auto& patch : patches_) patch->on_run_stopped(frame);
}

}  // namespace dream::boot
