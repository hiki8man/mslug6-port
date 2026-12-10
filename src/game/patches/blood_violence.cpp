#include <atomic>

#include "dream/runtime/system.h"

#include "runtime/boot/patches/patch.h"

namespace dream::boot {
namespace {

constexpr std::uint32_t kLiveViolence = 0x8c2ef838u;

class BloodViolence final : public Patch {
public:
    BloodViolence()
        : Patch({"blood_violence", "patch.blood_violence",
                 "Sync with the in-game Violence setting.", true, true}) {}

    bool configure(bool enabled, const PatchOptions& options) override {
        available_ = options.game_id == "mslug6" && options.atomiswave;
        return enabled && available_;
    }

    void request_live_change(bool enabled) override {
        if (available_)
            pending_.store(enabled ? 1 : 0);
    }

    void on_window_vblank(System& sys, const aica::Aica*) override {
        if (const int request = pending_.exchange(-1); request >= 0)
            sys.memory.write8(kLiveViolence, static_cast<std::uint8_t>(request));
    }

    std::optional<bool> live_value(System& sys) const override {
        if (!available_)
            return std::nullopt;
        return sys.memory.read8(kLiveViolence) != 0;
    }

private:
    bool available_ = false;
    std::atomic<int> pending_{-1};
};

}  // namespace

std::unique_ptr<Patch> make_blood_violence_patch() {
    return std::make_unique<BloodViolence>();
}

}  // namespace dream::boot
