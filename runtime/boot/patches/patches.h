#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace dream {
class System;
namespace aica {
class Aica;
}
namespace aw {
class Machine;
}
}  // namespace dream

namespace dream::boot {

struct PatchOptions {
    std::string_view game_id;
    bool atomiswave;
    bool accurate_load;
    bool paced_window;
};

class Patch;

class Patches {
public:
    Patches();
    ~Patches();

    bool configure(const std::filesystem::path& game_config, const PatchOptions& options,
                   std::string& error);
    void on_machine_ready(System& sys, aw::Machine* atomiswave);
    void on_guest_vblank(System& sys);
    void on_window_vblank(System& sys, const aica::Aica* aica);
    void on_display_render(std::uint64_t frame);
    void on_run_stopped(std::uint64_t frame);
    bool fast_forwarding() const noexcept { return fast_forwarding_; }

private:
    void update_fast_forwarding() noexcept;

    std::vector<std::unique_ptr<Patch>> patches_;
    // Cache the aggregate request for the per-sample audio callback.
    bool fast_forwarding_ = false;
};

}  // namespace dream::boot
