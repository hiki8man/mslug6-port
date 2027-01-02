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
class Checkpoint;
class System;
namespace aica {
class Aica;
}
namespace aw {
class Machine;
}
namespace pvr {
class Core;
}
namespace render {
struct Frame;
struct Polygon;
struct TextureInfo;
struct TextureTransform;
}  // namespace render
}  // namespace dream

namespace dream::boot {

struct PatchOptions {
    std::string_view game_id;
    bool atomiswave;
    bool accurate_load;
    bool window_presentation = false;
};

class Patch;
using PatchFactory = std::unique_ptr<Patch> (*)();
using TextureHash = std::function<std::uint64_t(const render::Polygon&)>;
using TextureTransformFilter = bool (*)(const render::TextureInfo&);

struct RenderBackgroundPatch {
    const Patch* patch;  // owned by Patches until the video worker exits
    std::uint32_t state;
};

class Patches {
public:
    explicit Patches(std::span<const PatchFactory> factories,
                     TextureTransformFilter filter = nullptr);
    ~Patches();

    bool configure(const std::filesystem::path& settings_path,
                   const std::filesystem::path& profile_dir, const PatchOptions& options,
                   std::string& error);
    bool configure(const PatchSettings& settings, const PatchOptions& options, std::string& error);
    std::vector<PatchMenuEntry> menu_entries() const;
    bool requires_full_height() const;
    void request_live_change(std::string_view key, int value);
    void sync_live_values(System& sys, const std::function<void(std::string_view, int)>& changed);
    void on_machine_ready(System& sys, aw::Machine* atomiswave);
    void on_pvr_ready(pvr::Core& core);
    void capture(Checkpoint& slot);
    void on_guest_vblank(System& sys);
    void on_window_vblank(System& sys, const aica::Aica* aica);
    void on_display_render(std::uint64_t frame);
    bool empty() const noexcept { return patches_.empty(); }
    TextureTransformFilter texture_filter() const noexcept { return texture_filter_; }
    // Created once when opening a video device. The callback borrows this registry.
    render::TextureTransform texture_transform() const;
    void on_texture_decoded(const render::TextureInfo& texture, std::uint64_t content_hash,
                            std::span<std::uint32_t> pixels) const;
    std::vector<RenderBackgroundPatch> capture_render_background(System& sys) const;
    static void on_render_background(std::span<const RenderBackgroundPatch> captured,
                                     render::Frame& frame, const render::Polygon& background,
                                     const TextureHash& texture_hash, bool show_overscan);
    void on_run_stopped(System& sys);

private:
    TextureTransformFilter texture_filter_;
    std::vector<std::unique_ptr<Patch>> patches_;
    std::vector<std::pair<Patch*, std::optional<int>>> live_patches_;
};

}  // namespace dream::boot
