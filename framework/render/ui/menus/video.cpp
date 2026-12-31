#include <algorithm>
#include <array>
#include <string>
#include <vector>

#include "dream/render/ui/overlay.h"
#include "dream/runtime/i18n.h"

#include "../filter_options.h"
#include "../widgets.h"

namespace dream::render::ui {

namespace {

constexpr auto kMenuBackends = [] {
    std::array<Backend, kBackends.size() + 1> options{Backend::Automatic};
    std::copy(kBackends.begin(), kBackends.end(), options.begin() + 1);
    return options;
}();

std::size_t filter_index(std::span<const VideoFilterOption> options, VideoFilter preferred) {
    const auto it = std::ranges::find(options, preferred, &VideoFilterOption::mode);
    return it == options.end() ? 0 : static_cast<std::size_t>(it - options.begin());
}

}  // namespace

PresentationOptions ImGuiOverlay::presentation() const {
    std::lock_guard lock(mutex_);
    return {crop_enabled_ && !crop_locked_ ? crop_ : VerticalCrop{}, stretch_};
}

void ImGuiOverlay::set_crop(VerticalCrop crop) {
    std::lock_guard lock(mutex_);
    crop_ = crop.available() ? crop : VerticalCrop{};
    crop_enabled_ = false;
}

void ImGuiOverlay::set_crop_locked(bool locked) {
    std::lock_guard lock(mutex_);
    crop_locked_ = locked;
}

VideoFilter ImGuiOverlay::video_filter() const {
    std::lock_guard lock(mutex_);
    const auto options = menu_filters(filters_, active_backend_, sprite_filters_available_);
    return options[filter_index(options, video_filter_)].mode;
}

VideoFilter ImGuiOverlay::fallback_video_filter(VideoFilter failed) const {
    std::lock_guard lock(mutex_);
    const auto options = menu_filters(filters_, active_backend_, sprite_filters_available_);
    // Never retry a failed default. Keep the saved preference for the next run.
    return options.front().mode == failed ? VideoFilter::Original : options.front().mode;
}

void ImGuiOverlay::set_video_filters(VideoFilterProfile profile, bool available) {
    std::lock_guard lock(mutex_);
    filters_ = profile;
    video_filter_ = filters_.default_mode();
    sprite_filters_available_ = available && profile.enabled;
}

void ImGuiOverlay::draw_video_page(Actions& actions, float scale) {
    draw_centered_text(dream::i18n::tr("menu.video"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    if (kBackends.size() > 1 && !match_mode_) {
        std::vector<std::string> backends;
        backends.reserve(kMenuBackends.size());
        int current = -1;
        for (const auto backend : kMenuBackends) {
            if (backend == preferred_backend_)
                current = static_cast<int>(backends.size());
            backends.emplace_back(backend == Backend::Automatic
                                      ? dream::i18n::tr("video.backend_auto")
                                      : backend_name(backend));
        }
        // A shared config may prefer a backend that this build does not include.
        const auto* missing = current < 0 ? backend_name(preferred_backend_) : nullptr;
        if (const auto next = choice_row("##video_backend", dream::i18n::tr("video.backend"), scale,
                                         backends, current, 0, true, missing)) {
            preferred_backend_ = kMenuBackends[static_cast<std::size_t>(*next)];
            backend_changed_ = true;
            save_config_toml();
        }
        nav().row("##active_backend", dream::i18n::tr("video.backend_active"), scale,
                  backend_name(active_backend_), false, RowKind::Disabled);
        if (backend_fallback_)
            draw_centered_text(dream::i18n::tr("video.backend_fallback"), kHintCol);
        if (backend_changed_ &&
            nav().row("##apply_backend", dream::i18n::tr("video.backend_restart"), scale))
            actions.restart_renderer = true;
    }
    const auto options = menu_filters(filters_, active_backend_, sprite_filters_available_);
    if (options.size() > 1) {
        std::vector<std::string> filters;
        filters.reserve(options.size());
        for (const auto& option : options) filters.emplace_back(dream::i18n::tr(option.label));
        const int index = static_cast<int>(filter_index(options, video_filter_));
        if (const auto next = choice_row("##video_filter", dream::i18n::tr("video.filter"), scale,
                                         filters, index)) {
            video_filter_ = options[static_cast<std::size_t>(*next)].mode;
            save_config_toml();
            actions.video_filter = video_filter_;
        }
    }

    if (crop_.available()) {
        const auto label = i18n::format("video.crop", {std::to_string(crop_.visible_height())});
        if (crop_locked_) {
            nav().row("##video_crop", label.c_str(), scale, i18n::tr("video.crop_locked"), false,
                      RowKind::Disabled);
        } else if (const auto crop = toggle_row("##video_crop", label.c_str(), scale, crop_enabled_,
                                                match_crop_)) {
            crop_enabled_ = *crop;
            save_config_toml();
            actions.presentation_changed = true;
        }
    }

    if (const auto stretch =
            toggle_row("##video_stretch", i18n::tr("video.stretch"), scale, stretch_)) {
        stretch_ = *stretch;
        save_config_toml();
        actions.presentation_changed = true;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (nav().row("##back6", dream::i18n::tr("ui.back"), scale))
        page_ = Page::Main;

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(dream::i18n::tr("video.hint"), kHintCol);
}

}  // namespace dream::render::ui
