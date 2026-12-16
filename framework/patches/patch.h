#pragma once

#include "patches.h"

namespace dream::boot {

class Patch {
public:
    virtual ~Patch() = default;

    const PatchMenuEntry& menu() const noexcept { return menu_; }
    std::string_view key() const noexcept { return menu_.key; }

    // The validated menu value is independent of whether run options allow activation.
    virtual bool configure(int value, const PatchOptions& options) = 0;
    virtual bool requires_full_height() const { return false; }
    virtual void request_live_change(int) {}
    virtual std::optional<int> live_value(System&) const { return std::nullopt; }
    virtual void on_machine_ready(System&, aw::Machine*) {}
    virtual void capture(Checkpoint&) {}
    virtual void on_guest_vblank(System&) {}
    virtual void on_window_vblank(System&, const aica::Aica*) {}
    virtual void on_display_render(std::uint64_t) {}
    virtual void on_texture_decoded(const render::TextureInfo&, std::uint64_t,
                                    std::span<std::uint32_t>) const {}
    // Capture guest state before enqueuing a screen render. Only participating patches
    // are called on the video thread, after preparing that frame's textures.
    virtual std::optional<std::uint32_t> capture_render_background(System&) const {
        return std::nullopt;
    }
    virtual void on_render_background(std::uint32_t, render::Frame&, const render::Polygon&,
                                      const TextureHash&, bool) const {}
    virtual void on_run_stopped(System&) {}

protected:
    explicit Patch(PatchMenuEntry menu) : menu_(menu) {}

private:
    PatchMenuEntry menu_;
};

}  // namespace dream::boot
