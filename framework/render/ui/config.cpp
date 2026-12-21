#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "dream/log_settings.h"
#include "dream/render/ui/overlay.h"
#include "dream/runtime/i18n.h"

#include "filter_options.h"

namespace dream::render::ui {

namespace {

std::string trim_copy(std::string_view s) {
    while (!s.empty() &&
           (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n'))
        s.remove_prefix(1);
    while (!s.empty() &&
           (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return std::string(s);
}

// Keep existing crop_<height>p preferences specific to the declared output height.
std::string crop_key(VerticalCrop crop) {
    return "crop_" + std::to_string(crop.visible_height()) + "p";
}

}  // namespace

void ImGuiOverlay::set_config_path(std::string path) {
    std::lock_guard lock(mutex_);
    config_path_ = std::move(path);
    logging_.reset();
    audio_levels_ = {};
    crop_enabled_ = false;
    stretch_ = false;
    load_config_toml();
    if (match_mode_)
        crop_enabled_ = match_crop_;
}

void ImGuiOverlay::load_patches_from_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return;
    std::string line;
    std::string section;
    const auto crop_setting = crop_key(crop_);
    bool seen_video_crop = false;
    std::optional<VideoFilter> saved_filter;
    std::optional<bool> legacy_xbrz;
    bool legacy_xbrz_2x = false;
    bool legacy_scale_hq = false;
    while (std::getline(in, line)) {
        const auto hash = line.find('#');
        if (hash != std::string::npos)
            line.resize(hash);
        const std::string trimmed = trim_copy(line);
        if (trimmed.empty())
            continue;
        if (trimmed.front() == '[' && trimmed.back() == ']') {
            section = trim_copy(std::string_view(trimmed).substr(1, trimmed.size() - 2));
            continue;
        }
        const auto eq = trimmed.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = trim_copy(std::string_view(trimmed).substr(0, eq));
        const std::string v = trim_copy(std::string_view(trimmed).substr(eq + 1));
        if (section == "audio") {
            int level = 0;
            const auto [end, error] = std::from_chars(v.data(), v.data() + v.size(), level);
            if (error != std::errc{} || end != v.data() + v.size())
                continue;
            level = std::clamp(level, 0, 100);
            if (k == "master")
                audio_levels_.master = level;
            else if (k == "music")
                audio_levels_.music = level;
            else if (k == "effects")
                audio_levels_.effects = level;
            else if (k == "voice")
                audio_levels_.voice = level;
            continue;
        }
        if (section == "video") {
            if (k == "backend") {
                preferred_backend_ =
                    v.size() >= 2 && v.front() == '"' && v.back() == '"'
                        ? parse_backend(std::string_view(v).substr(1, v.size() - 2))
                        : Backend::Automatic;
            } else if (crop_.available() && k == crop_setting) {
                crop_enabled_ = (v == "true");
                seen_video_crop = true;
            } else if (k == "stretch") {
                stretch_ = (v == "true");
            } else if (k == "filter" && v.size() >= 2 && v.front() == '"' && v.back() == '"') {
                const auto key = std::string_view(v).substr(1, v.size() - 2);
                const auto found = std::ranges::find(kVideoFilters, key, &VideoFilterOption::key);
                if (found != kVideoFilters.end())
                    saved_filter = found->mode;
                else if (key == "scale_nx_plus_3x" || key == "scale2x" || key == "scale_hq_2x")
                    saved_filter = VideoFilter::ScaleNxPlus;
                else if (key == "sprite_linear")
                    saved_filter = VideoFilter::Original;
            } else if (k == "sprite_xbrz_auto") {
                legacy_xbrz = (v == "true");
            } else if (k == "sprite_xbrz_2x") {
                legacy_xbrz_2x = (v == "true");
            } else if (k == "scale_hq_2x") {
                legacy_scale_hq = (v == "true");
            }
            continue;
        }
        if (section != "patches")
            continue;
        if (crop_.available() && k == crop_setting && !seen_video_crop) {
            crop_enabled_ = (v == "true");
            continue;
        }
    }
    if (saved_filter)
        video_filter_ = *saved_filter;
    else if (legacy_xbrz.value_or(legacy_xbrz_2x))
        video_filter_ = VideoFilter::SpriteXbrzAuto;
    else
        video_filter_ = legacy_scale_hq ? VideoFilter::ScaleNxPlus : VideoFilter::Original;
    PatchSettings settings;
    std::string error;
    if (!patches_.empty() && read_patch_settings(path, settings, error)) {
        for (auto& item : patches_) {
            if (item.menu.persistent())
                item.value = item.menu.configured_value(settings).value_or(item.value);
        }
    }
}

void ImGuiOverlay::load_config_toml() {
    if (config_path_.empty())
        return;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path cfg_p(config_path_);
    if (fs::is_regular_file(cfg_p, ec)) {
        // Logging is configured at launch. Keep its preferences when rewriting the other tables.
        if (!match_mode_)
            logging_ = log::read_settings_if_present(cfg_p);
        std::ifstream in(cfg_p, std::ios::binary);
        if (in) {
            const std::string text((std::istreambuf_iterator<char>(in)), {});
            arcade_map_ = ArcadeInputMap::from_text(text);
        }
        load_patches_from_file(config_path_);
        dream::i18n::global().set_language(arcade_map_.language);
        arcade_map_.language = dream::i18n::global().language();
        return;
    }

    // One-time automatic migration from legacy patches.toml / bindings.txt.
    const fs::path dir = cfg_p.parent_path();
    const fs::path legacy_patches = dir / "patches.toml";
    const fs::path legacy_bindings = dir / "bindings.txt";
    bool migrated = false;
    if (fs::is_regular_file(legacy_patches, ec)) {
        load_patches_from_file(legacy_patches.string());
        migrated = true;
    }
    if (fs::is_regular_file(legacy_bindings, ec)) {
        std::ifstream in(legacy_bindings, std::ios::binary);
        if (in) {
            const std::string text((std::istreambuf_iterator<char>(in)), {});
            arcade_map_ = ArcadeInputMap::from_text(text);
            migrated = true;
        }
    }
    dream::i18n::global().set_language(arcade_map_.language);
    arcade_map_.language = dream::i18n::global().language();
    if (migrated)
        save_config_toml();
}

void ImGuiOverlay::save_config_toml() const {
    if (match_mode_ || config_path_.empty())
        return;
    std::ofstream out(config_path_, std::ios::binary | std::ios::trunc);
    if (!out)
        return;
    out << "# Arcade configuration.\n\n";
    out << "[general]\n";
    out << "language = \"" << (arcade_map_.language.empty() ? "en" : arcade_map_.language)
        << "\"\n\n";
    out << "[video]\n";
    out << "backend = \"" << backend_key(preferred_backend_) << "\"\n";
    out << "stretch = " << (stretch_ ? "true" : "false") << "\n";
    if (crop_.available())
        out << crop_key(crop_) << " = " << (crop_enabled_ ? "true" : "false") << "\n";
    const auto filter = std::ranges::find(kVideoFilters, video_filter_, &VideoFilterOption::mode);
    out << "filter = \"" << filter->key << "\"\n\n";
    // Preserve inactive preferences across builds without adding unsupported
    // controls to a fresh configuration.
    if (audio_menu_ != AudioMenu::Hidden || audio_levels_ != AudioLevels{}) {
        out << "[audio]\n";
        out << "master = " << audio_levels_.master << "\n";
        if (audio_menu_ == AudioMenu::Groups ||
            audio_levels_ != AudioLevels{audio_levels_.master}) {
            out << "music = " << audio_levels_.music << "\n";
            out << "effects = " << audio_levels_.effects << "\n";
            out << "voice = " << audio_levels_.voice << "\n";
        }
        out << "\n";
    }
    if (logging_)
        log::write_settings(out, *logging_);
    out << "[patches]\n";
    for (const auto& item : patches_) {
        if (!item.menu.persistent())
            continue;
        out << item.menu.key << " = ";
        if (item.menu.option.kind == MenuOption::Kind::Bool)
            out << (item.value ? "true" : "false");
        else
            out << item.value;
        out << "  # " << item.menu.description << "\n";
    }
    out << "\n" << arcade_map_.to_toml_input_section();
}

}  // namespace dream::render::ui
