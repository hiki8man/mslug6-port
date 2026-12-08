#pragma once

#include "patches.h"

namespace dream::boot {

class Patch {
public:
    virtual ~Patch() = default;

    std::string_view key() const noexcept { return key_; }
    bool enabled_by_default() const noexcept { return enabled_by_default_; }

    // Return the effective setting after applying the run options.
    virtual bool configure(bool enabled, const PatchOptions& options) = 0;
    virtual void on_machine_ready(System&, aw::Machine*) {}
    virtual void on_guest_vblank(System&) {}
    virtual void on_window_vblank(System&, const aica::Aica*) {}
    virtual void on_display_render(std::uint64_t) {}
    virtual void on_run_stopped(std::uint64_t) {}
    virtual bool fast_forwarding() const noexcept { return false; }

protected:
    Patch(std::string_view key, bool enabled_by_default)
        : key_(key), enabled_by_default_(enabled_by_default) {}

private:
    std::string_view key_;
    bool enabled_by_default_;
};

}  // namespace dream::boot
