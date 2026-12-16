#include "dream/runtime/system.h"

#include "display_dips.h"
#include "game/hooks/runtime.h"
#include "game/patches/registry.h"
#include "patches/patch.h"

namespace dream::mslug6::patches {
namespace {

constexpr std::uint32_t kFullBright = 0xffffffffu;
constexpr std::uint32_t kOpeningFadeColour = 0xffc0c0bfu;

class MaximumBrightness;
MaximumBrightness* active_maximum_brightness = nullptr;

class MaximumBrightness final : public boot::Patch {
public:
    MaximumBrightness()
        : Patch({"maximum_brightness", "patch.maximum_brightness",
                 "Force maximum brightness for the scene, opening fades, and Rush gauge.",
                 MenuOption::toggle(true)}) {}

    ~MaximumBrightness() override {
        if (active_maximum_brightness == this)
            active_maximum_brightness = nullptr;
    }

    bool configure(int value, const boot::PatchOptions& options) override {
        const bool enabled = value != 0;
        if (enabled && options.game_id == "mslug6" && options.atomiswave)
            active_maximum_brightness = this;
        else if (active_maximum_brightness == this)
            active_maximum_brightness = nullptr;
        return active_maximum_brightness == this;
    }

    void on_guest_vblank(System& sys) override {
        if (active_maximum_brightness != this)
            return;

        // ax3001's DIP 3 Maximum Brightness bit (0x8c386938 bit 28) selects between
        // 0xFFFFFFFF (100% brightness) and 0xFFC0C0C0 (75% default) when the guest
        // initializes the scene colour modulation at 0x8c6e83e0 (0x8c0ae508 / 0x8c0c87a2).
        // Because fn_8c05add0 clears 0x8c386938 to 0 before calling scene init in the same
        // frame, also upgrade 0x8c6e83e0 whenever it sits at the exact 75% default value
        // (preserving all darker fade-in / fade-out transitions).
        const auto dips = sys.memory.read32(kDisplayDips);
        if (!(dips & kMaximumBrightnessDip))
            sys.memory.write32(kDisplayDips, dips | kMaximumBrightnessDip);

        constexpr std::uint32_t kSceneModulation = 0x8c6e83e0u;
        constexpr std::uint32_t kDimDefault = 0xffc0c0c0u;
        if (sys.memory.read32(kSceneModulation) == kDimDefault)
            sys.memory.write32(kSceneModulation, kFullBright);
    }
};

}  // namespace

std::uint32_t opening_fade_colour() noexcept {
    // The opening scenes set FOG_COL_RAM separately from the scene modulation.
    // Keep each scene's fade table, which controls the transition timing.
    return active_maximum_brightness ? kFullBright : kOpeningFadeColour;
}

std::uint32_t rush_gauge_colour(std::uint32_t colour) noexcept {
    if (!active_maximum_brightness)
        return colour;

    // The normal fill fixes red at 0xc0 and ramps green from 0 to 0xc0.
    // Scale both channels together so the four segments keep their hue.
    constexpr std::uint32_t kBaseRed = 0xc0u;
    const auto green = (colour >> 8) & 0xffu;
    const auto bright_green = (green * 0xffu + kBaseRed / 2) / kBaseRed;
    return (colour & 0xff0000ffu) | 0x00ff0000u | (bright_green << 8);
}

std::unique_ptr<boot::Patch> make_maximum_brightness_patch() {
    return std::make_unique<MaximumBrightness>();
}

}  // namespace dream::mslug6::patches
