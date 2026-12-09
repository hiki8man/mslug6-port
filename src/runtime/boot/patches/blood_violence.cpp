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

    void on_guest_vblank(System&) override {
        // Synced live bidirectionally with guest RAM 0x8c2ef838 in boot_main.cpp so the in-game
        // TEST menu / SRAM setting is respected instead of being overwritten every frame.
    }

private:
    bool enabled_ = false;
};

}  // namespace

std::unique_ptr<Patch> make_blood_violence_patch() {
    return std::make_unique<BloodViolence>();
}

}  // namespace dream::boot
