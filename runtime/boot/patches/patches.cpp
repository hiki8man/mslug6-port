#include "patch.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <toml.hpp>

namespace dream::boot {

std::unique_ptr<Patch> make_maximum_brightness_patch();
std::unique_ptr<Patch> make_fast_cart_dma_patch();
std::unique_ptr<Patch> make_idle_skip_patch();
std::unique_ptr<Patch> make_fast_section_112_patch();

namespace {

constexpr std::array kPatchFactories = {
    make_maximum_brightness_patch,
    make_fast_cart_dma_patch,
    make_idle_skip_patch,
    make_fast_section_112_patch,
};

using PatchSettings = std::map<std::string, bool, std::less<>>;

bool read_config(const std::filesystem::path& path,
                 const std::vector<std::unique_ptr<Patch>>& patches, PatchSettings& settings,
                 std::string& error) {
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
        error = prefix + "expected a [patches] table";
        return false;
    }
    for (const auto& [key, value] : *table) {
        const auto enabled = value.value_exact<bool>();
        if (!enabled) {
            error = prefix + std::string(key.str()) + " must be true or false";
            return false;
        }
        const bool registered = std::ranges::any_of(patches, [&](const auto& patch) {
            return patch->key() == key.str();
        });
        if (!registered) {
            error = prefix + "unknown patch " + std::string(key.str());
            return false;
        }
        settings.emplace(key.str(), *enabled);
    }
    return true;
}

}  // namespace

Patches::Patches() {
    patches_.reserve(kPatchFactories.size());
    for (const auto create : kPatchFactories)
        patches_.push_back(create());
}

Patches::~Patches() = default;

bool Patches::configure(const std::filesystem::path& game_config, const PatchOptions& options,
                        std::string& error) {
    const bool has_patch_config = options.game_id == "mslug6" && options.atomiswave;
    PatchSettings settings;
    if (has_patch_config &&
        !read_config(game_config.parent_path() / "patches.toml", patches_, settings, error))
        return false;

    std::string status;
    for (auto& patch : patches_) {
        const auto setting = settings.find(patch->key());
        const bool requested = setting == settings.end() ? patch->enabled_by_default()
                                                         : setting->second;
        const bool enabled = patch->configure(requested, options);
        if (has_patch_config) {
            status += ' ';
            status += patch->key();
            status += enabled ? "=on" : "=off";
        }
    }
    if (has_patch_config)
        std::printf("mslug6 patches:%s\n", status.c_str());
    update_fast_forwarding();
    return true;
}

void Patches::on_machine_ready(System& sys, aw::Machine* atomiswave) {
    for (auto& patch : patches_)
        patch->on_machine_ready(sys, atomiswave);
    update_fast_forwarding();
}

void Patches::on_guest_vblank(System& sys) {
    for (auto& patch : patches_)
        patch->on_guest_vblank(sys);
    update_fast_forwarding();
}

void Patches::on_window_vblank(System& sys, const aica::Aica* aica) {
    for (auto& patch : patches_)
        patch->on_window_vblank(sys, aica);
    update_fast_forwarding();
}

void Patches::on_display_render(std::uint64_t frame) {
    for (auto& patch : patches_)
        patch->on_display_render(frame);
    update_fast_forwarding();
}

void Patches::on_run_stopped(std::uint64_t frame) {
    for (auto& patch : patches_)
        patch->on_run_stopped(frame);
    fast_forwarding_ = false;
}

void Patches::update_fast_forwarding() noexcept {
    fast_forwarding_ = std::ranges::any_of(patches_, [](const auto& patch) {
        return patch->fast_forwarding();
    });
}

}  // namespace dream::boot
