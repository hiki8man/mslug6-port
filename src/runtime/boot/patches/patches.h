#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dream/runtime/patch_menu.h"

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
};

class Patch;
using PatchFactory = std::unique_ptr<Patch> (*)();

class Patches {
public:
    explicit Patches(std::span<const PatchFactory> factories);
    ~Patches();

    bool configure(const std::filesystem::path& game_config, const PatchOptions& options,
                   std::string& error);
    std::vector<PatchMenuEntry> menu_entries() const;
    void request_live_change(std::string_view key, bool enabled);
    void sync_live_values(System& sys, const std::function<void(std::string_view, bool)>& changed);
    void on_machine_ready(System& sys, aw::Machine* atomiswave);
    void on_guest_vblank(System& sys);
    void on_window_vblank(System& sys, const aica::Aica* aica);
    void on_display_render(std::uint64_t frame);
    void on_run_stopped(std::uint64_t frame);

private:
    std::vector<std::unique_ptr<Patch>> patches_;
    std::vector<std::pair<Patch*, std::optional<bool>>> live_patches_;
};

}  // namespace dream::boot
