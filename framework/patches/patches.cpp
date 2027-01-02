#include <algorithm>
#include <cstdio>

#include "dream/render/display_list.h"
#include "dream/render/texture.h"

#include "patch.h"

namespace dream::boot {

Patches::Patches(std::span<const PatchFactory> factories, TextureTransformFilter filter)
    : texture_filter_(filter) {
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
    // Empty paths select the compiled defaults without consulting the working directory.
    if (!settings_path.empty() || !profile_dir.empty()) {
        std::error_code ec;
        const bool legacy = !std::filesystem::exists(settings_path, ec);
        const auto path = legacy ? profile_dir / "patches.toml" : settings_path;
        if (!read_patch_settings(path, settings, error, legacy))
            return false;
    }
    return configure(settings, options, error);
}

bool Patches::configure(const PatchSettings& settings, const PatchOptions& options,
                        std::string& error) {
    std::string status;
    for (auto& patch : patches_) {
        const auto& menu = patch->menu();
        const auto requested = menu.configured_value(settings);
        if (!requested || !menu.option.accepts(*requested)) {
            error = std::string("Invalid [patches].") + menu.key +
                    (menu.option.kind == MenuOption::Kind::Bool
                         ? " (expected true or false)"
                         : " (expected integer in " + std::to_string(menu.option.first) + ".." +
                               std::to_string(menu.option.last) + ")");
            return false;
        }
        const bool enabled = patch->configure(*requested, options);
        status += ' ';
        status += patch->key();
        if (menu.option.kind == MenuOption::Kind::Bool)
            status += enabled ? "=on" : "=off";
        else
            status += "=" + std::to_string(*requested) + (enabled ? "" : " (inactive)");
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

void Patches::request_live_change(std::string_view key, int value) {
    for (const auto& [patch, last] : live_patches_) {
        if (patch->key() == key) {
            if (patch->menu().option.accepts(value))
                patch->request_live_change(value);
            return;
        }
    }
}

void Patches::sync_live_values(System& sys,
                               const std::function<void(std::string_view, int)>& changed) {
    for (auto& [patch, last] : live_patches_) {
        const auto value = patch->live_value(sys);
        if (value && value != last && patch->menu().option.accepts(*value)) {
            last = value;
            changed(patch->key(), *value);
        }
    }
}

void Patches::on_machine_ready(System& sys, aw::Machine* atomiswave) {
    for (auto& patch : patches_) patch->on_machine_ready(sys, atomiswave);
}

void Patches::on_pvr_ready(pvr::Core& core) {
    for (auto& patch : patches_) patch->on_pvr_ready(core);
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

render::TextureTransform Patches::texture_transform() const {
    // Keep the conservative path for unannotated patches, even when currently
    // disabled. Live settings can change without recreating the texture cache.
    if (std::ranges::all_of(patches_, [](const auto& patch) {
            return dynamic_cast<const NonTexturePatch*>(patch.get()) != nullptr;
        }))
        return {};
    return {[this](const render::TextureInfo& info, std::uint64_t hash,
                   std::span<std::uint32_t> pixels) { on_texture_decoded(info, hash, pixels); },
            texture_filter_};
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
    for (const auto& [patch, state] : captured) {
        if (frame.has_native()) {
            if (!patch->may_patch_background(state, frame, background, texture_hash, show_overscan))
                continue;
            frame.materialize_vertices();
        }
        patch->on_render_background(state, frame, background, texture_hash, show_overscan);
    }
}

void Patches::on_run_stopped(System& sys) {
    for (auto& patch : patches_) patch->on_run_stopped(sys);
}

}  // namespace dream::boot
