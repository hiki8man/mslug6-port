#include "patch.h"

#include "dream/runtime/system.h"

namespace dream::boot {
namespace {

class MaximumBrightness final : public Patch {
public:
    MaximumBrightness() : Patch("maximum_brightness", false) {}

    bool configure(bool enabled, const PatchOptions&) override {
        enabled_ = enabled;
        return enabled_;
    }

    void on_guest_vblank(System& sys) override {
        if (!enabled_)
            return;

        // ax3001's DIP 3 Maximum Brightness bit. The guest applies it when it initializes
        // the scene's colour modulation, which preserves the game's fades and effects.
        constexpr std::uint32_t kDisplayDips = 0x8c386938;
        constexpr std::uint32_t kMaximumBrightness = 0x10000000;
        const auto dips = sys.memory.read32(kDisplayDips);
        if (!(dips & kMaximumBrightness))
            sys.memory.write32(kDisplayDips, dips | kMaximumBrightness);
    }

private:
    bool enabled_ = false;
};

}  // namespace

std::unique_ptr<Patch> make_maximum_brightness_patch() {
    return std::make_unique<MaximumBrightness>();
}

}  // namespace dream::boot
