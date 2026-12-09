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
    bool is_enabled(std::string_view key) const noexcept;
    void on_machine_ready(System& sys, aw::Machine* atomiswave);
    void on_guest_vblank(System& sys);
    void on_window_vblank(System& sys, const aica::Aica* aica);
    void on_display_render(std::uint64_t frame);
    void on_run_stopped(std::uint64_t frame);

private:
    std::vector<std::unique_ptr<Patch>> patches_;
    std::vector<std::string> enabled_keys_;
};

}  // namespace dream::boot
