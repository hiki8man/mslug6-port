#include "patch.h"

namespace dream::boot {
namespace {

// Presentation crop option: crops top and bottom 16 guest lines (640x480 -> 640x448)
// and adjusts the window's aspect ratio / scaling to 640:448 (10:7).
// Applied by boot_main.cpp / Presenter when patches.is_enabled("crop_448p") is true.
class Crop448p final : public Patch {
public:
    Crop448p() : Patch("crop_448p", false) {}

    bool configure(bool enabled, const PatchOptions& options) override {
        return enabled && options.game_id == "mslug6" && options.atomiswave;
    }
};

}  // namespace

std::unique_ptr<Patch> make_remove_letterbox_patch() {
    return std::make_unique<Crop448p>();
}

}  // namespace dream::boot
