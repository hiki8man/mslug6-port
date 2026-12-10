#include "dream/runtime/system.h"

#include "runtime/boot/patches/patch.h"

namespace dream::boot {
namespace {

class MaximumBrightness final : public Patch {
public:
    MaximumBrightness()
        : Patch({"maximum_brightness", "patch.maximum_brightness",
                 "Force the game's hidden DIP 3 Maximum Brightness setting.", true}) {}

    bool configure(bool enabled, const PatchOptions& options) override {
        enabled_ = enabled && options.game_id == "mslug6" && options.atomiswave;
        return enabled_;
    }

    void on_guest_vblank(System& sys) override {
        if (!enabled_)
            return;

        // ax3001's DIP 3 Maximum Brightness bit (0x8c386938 bit 28) selects between
        // 0xFFFFFFFF (100% brightness) and 0xFFC0C0C0 (75% default) when the guest
        // initializes the scene colour modulation at 0x8c6e83e0 (0x8c0ae508 / 0x8c0c87a2).
        // Because fn_8c05add0 clears 0x8c386938 to 0 before calling scene init in the same
        // frame, also upgrade 0x8c6e83e0 whenever it sits at the exact 75% default value
        // (preserving all darker fade-in / fade-out transitions).
        constexpr std::uint32_t kDisplayDips = 0x8c386938u;
        constexpr std::uint32_t kMaximumBrightness = 0x10000000u;
        const auto dips = sys.memory.read32(kDisplayDips);
        if (!(dips & kMaximumBrightness))
            sys.memory.write32(kDisplayDips, dips | kMaximumBrightness);

        constexpr std::uint32_t kSceneModulation = 0x8c6e83e0u;
        constexpr std::uint32_t kDimDefault = 0xffc0c0c0u;
        constexpr std::uint32_t kFullBright = 0xffffffffu;
        if (sys.memory.read32(kSceneModulation) == kDimDefault)
            sys.memory.write32(kSceneModulation, kFullBright);
    }

private:
    bool enabled_ = false;
};

}  // namespace

std::unique_ptr<Patch> make_maximum_brightness_patch() {
    return std::make_unique<MaximumBrightness>();
}

}  // namespace dream::boot
