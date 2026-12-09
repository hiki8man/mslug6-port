#include "dream/runtime/system.h"

#include "patch.h"

namespace dream::boot {
namespace {

class BloodViolence final : public Patch {
public:
    BloodViolence() : Patch("blood_violence", true) {}

    bool configure(bool enabled, const PatchOptions& options) override {
        enabled_ = enabled && options.game_id == "mslug6" && options.atomiswave;
        return enabled_;
    }

    void on_guest_vblank(System& sys) override {
        if (!enabled_)
            return;

        // ax3001's runtime violence/blood flag (loaded from SRAM 0x8ce93449 at boot,
        // checked by fn_8c062b4a). Enabling it restores red blood and full special
        // death animations such as burning soldiers without modifying saved flash.
        constexpr std::uint32_t kViolenceFlag = 0x8c2ef838u;
        if (sys.memory.read8(kViolenceFlag) == 0)
            sys.memory.write8(kViolenceFlag, 1);
    }

private:
    bool enabled_ = false;
};

}  // namespace

std::unique_ptr<Patch> make_blood_violence_patch() {
    return std::make_unique<BloodViolence>();
}

}  // namespace dream::boot
