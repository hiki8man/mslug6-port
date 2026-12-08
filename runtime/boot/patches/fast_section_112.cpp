#include "patch.h"

#include <cstdio>
#include <cstdlib>

#include "dream/runtime/aica/aica.h"
#include "dream/runtime/system.h"

namespace dream::aica {
void set_audio_paused(bool paused) noexcept;
}

namespace dream::boot {
namespace {

class FastSection112 final : public Patch {
public:
    FastSection112() : Patch("fast_section_112", true) {}

    bool configure(bool enabled, const PatchOptions& options) override;
    void on_window_vblank(System& sys, const aica::Aica* aica) override;
    void on_display_render(std::uint64_t frame) override;
    void on_run_stopped(std::uint64_t frame) override;
    bool fast_forwarding() const noexcept override { return fast_forwarding_; }

private:
    void set_fast_forward(bool fast, bool pause, std::uint64_t frame, const char* reason);

    bool enabled_ = false;
    bool trace_ = false;
    unsigned stale_vblanks_ = 0;
    bool picture_ready_ = false;
    bool was_waiting_ = false;
    bool armed_ = false;
    bool fast_forwarding_ = false;
    bool audio_paused_ = false;
};

bool FastSection112::configure(bool enabled, const PatchOptions& options) {
    enabled_ = enabled && options.game_id == "mslug6" && options.atomiswave &&
               options.paced_window && !options.accurate_load;
    trace_ = std::getenv("DREAM_MSLUG6_112_TRACE") != nullptr;
    aica::set_audio_paused(false);
    return enabled_;
}

void FastSection112::on_window_vblank(System& sys, const aica::Aica* aica) {
    if (!enabled_)
        return;

    // ax3001's script cursor stays on this specific 1-1-2 command while it opens the
    // map animation archive. The same archive and loader are also used in other scenes.
    constexpr std::uint32_t kScriptCursor = 0x8c3fb844u;
    constexpr std::uint32_t kOpenSection112Animation = 0x8c309462u;
    constexpr std::uint32_t kMapAnimationLoadState = 0x8cb49e60u;
    constexpr std::uint32_t kOpeningMapAnimation = 0xfffffffeu;
    const bool waiting = sys.memory.read32(kScriptCursor) == kOpenSection112Animation &&
                         sys.memory.read32(kMapAnimationLoadState) == kOpeningMapAnimation;
    if (waiting && !was_waiting_)
        armed_ = true;
    was_waiting_ = waiting;

    // Battle renders every other VBlank. The measured gap is six VBlanks with no
    // picture, so skip at most five waits, even if the loader takes longer.
    constexpr unsigned kLastFastVBlank = 6;
    if (picture_ready_)
        picture_ready_ = false;
    else if (stale_vblanks_ <= kLastFastVBlank)
        ++stale_vblanks_;
    if (stale_vblanks_ > kLastFastVBlank)
        armed_ = false;

    const bool fast = armed_ && stale_vblanks_ >= 2;
    const bool pause = fast && aica && aica->mixer.active_channels() > 0;
    set_fast_forward(fast, pause, sys.spg.frames(), fast ? "loading" : "pacing");
}

void FastSection112::on_display_render(std::uint64_t frame) {
    if (!enabled_)
        return;
    picture_ready_ = true;
    stale_vblanks_ = 0;
    armed_ = false;
    set_fast_forward(false, false, frame, "display render");
}

void FastSection112::on_run_stopped(std::uint64_t frame) {
    set_fast_forward(false, false, frame, "run stopped");
}

void FastSection112::set_fast_forward(bool fast, bool pause, std::uint64_t frame, const char* reason) {
    if (pause != audio_paused_)
        aica::set_audio_paused(pause);
    if (trace_ && (fast != fast_forwarding_ || pause != audio_paused_))
        std::fprintf(stderr, "mslug6 1-1-2: frame=%llu fast=%d aica_paused=%d (%s)\n",
                     static_cast<unsigned long long>(frame), fast, pause, reason);
    fast_forwarding_ = fast;
    audio_paused_ = pause;
}

}  // namespace

std::unique_ptr<Patch> make_fast_section_112_patch() {
    return std::make_unique<FastSection112>();
}

}  // namespace dream::boot
