#include <algorithm>
#include <array>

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

// Restrict the menu and the active filter without replacing a saved preference
// that can be used again when switching to a different renderer.
std::span<const VideoFilterOption> menu_filters(Backend backend, bool sprite_filters_available) {
    constexpr auto options = std::span{kVideoFilters};
    static_assert(options[0].mode == VideoFilter::Original);
    static_assert(options[1].mode == VideoFilter::LinearSoftening);
    if (!sprite_filters_available)
        return options.first<1>();
    if (!supports_advanced_filters(backend))
        return options.first<2>();
    return options;
}

std::size_t filter_index(std::span<const VideoFilterOption> options, VideoFilter preferred) {
    const auto it = std::ranges::find(options, preferred, &VideoFilterOption::mode);
    return it == options.end() ? 0 : static_cast<std::size_t>(it - options.begin());
}

}  // namespace

bool ImGuiOverlay::crop_448p() const {
    std::lock_guard lock(mutex_);
    return crop_448p_ && !crop_448p_locked_;
}

void ImGuiOverlay::set_crop_448p_locked(bool locked) {
    std::lock_guard lock(mutex_);
    crop_448p_locked_ = locked;
}

VideoFilter ImGuiOverlay::video_filter() const {
    std::lock_guard lock(mutex_);
    const auto options = menu_filters(active_backend_, sprite_filters_available_);
    return options[filter_index(options, video_filter_)].mode;
}

void ImGuiOverlay::set_sprite_filters_available(bool available) {
    std::lock_guard lock(mutex_);
    sprite_filters_available_ = available;
}

void ImGuiOverlay::draw_video_page(Actions& actions, float scale) {
    draw_centered_text(dream::i18n::tr("menu.video"), kTitleCol);
    ImGui::Separator();
    ImGui::Spacing();

    if constexpr (kBackends.size() > 1) {
        const auto label = preferred_backend_ == Backend::Automatic
                               ? dream::i18n::tr("video.backend_auto")
                               : backend_name(preferred_backend_);
        bool backend_focused = false;
        const bool backend_clicked = mame_row("##video_backend", dream::i18n::tr("video.backend"),
                                              scale, label, true, &backend_focused);
        const bool backend_left = backend_focused && ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
        if (backend_clicked || backend_left ||
            (backend_focused && ImGui::IsKeyPressed(ImGuiKey_RightArrow))) {
            const auto found = std::ranges::find(kMenuBackends, preferred_backend_);
            const auto count = kMenuBackends.size();
            const auto current = static_cast<std::size_t>(found - kMenuBackends.begin());
            preferred_backend_ = kMenuBackends[(current + (backend_left ? count - 1 : 1)) % count];
            backend_changed_ = true;
            save_config_toml();
        }
        ImGui::BeginDisabled();
        mame_row("##active_backend", dream::i18n::tr("video.backend_active"), scale,
                 backend_name(active_backend_));
        ImGui::EndDisabled();
        if (backend_fallback_)
            draw_centered_text(dream::i18n::tr("video.backend_fallback"), kHintCol);
        if (backend_changed_ &&
            mame_row("##apply_backend", dream::i18n::tr("video.backend_restart"), scale))
            actions.restart_renderer = true;
    }
    const auto options = menu_filters(active_backend_, sprite_filters_available_);
    const auto index = filter_index(options, video_filter_);
    bool foc_filter = false;
    ImGui::BeginDisabled(!sprite_filters_available_);
    const bool click_filter =
        mame_row("##video_filter", dream::i18n::tr("video.filter"), scale,
                 dream::i18n::tr(options[index].label), sprite_filters_available_, &foc_filter);
    ImGui::EndDisabled();
    const bool left_filter = foc_filter && ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
    if (sprite_filters_available_ &&
        (click_filter || left_filter || (foc_filter && ImGui::IsKeyPressed(ImGuiKey_RightArrow)))) {
        const auto count = options.size();
        const auto next = (index + (left_filter ? count - 1 : 1)) % count;
        video_filter_ = options[next].mode;
        save_config_toml();
        actions.video_filter = video_filter_;
    }

    bool foc_crop = false;
    ImGui::BeginDisabled(crop_448p_locked_);
    const bool click_crop = mame_row("##video_crop_448p", dream::i18n::tr("video.crop_448p"), scale,
                                     crop_448p_locked_ ? dream::i18n::tr("video.crop_448p_locked")
                                     : crop_448p_      ? dream::i18n::tr("ui.on")
                                                       : dream::i18n::tr("ui.off"),
                                     crop_448p_ && !crop_448p_locked_, &foc_crop);
    ImGui::EndDisabled();
    if (!crop_448p_locked_ &&
        (click_crop || (foc_crop && (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) ||
                                     ImGui::IsKeyPressed(ImGuiKey_RightArrow))))) {
        crop_448p_ = !crop_448p_;
        save_config_toml();
        actions.crop_448p_changed = true;
        actions.crop_448p_value = crop_448p_;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (mame_row("##back6", dream::i18n::tr("ui.back"), scale))
        page_ = Page::Main;

    ImGui::Spacing();
    ImGui::Separator();
    draw_centered_text(dream::i18n::tr("video.hint"), kHintCol);
}

}  // namespace dream::render::ui
