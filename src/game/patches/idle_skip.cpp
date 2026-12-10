#include "runtime/boot/patches/patch.h"

namespace dream::sh4 {
void set_idle_skip(bool enabled) noexcept;
}

namespace dream::boot {
namespace {

class IdleSkip final : public Patch {
public:
    IdleSkip()
        : Patch({"idle_skip", "patch.idle_skip",
                 "Advance to the next event when the idle thread repeatedly yields to itself.",
                 true}) {}

    bool configure(bool enabled, const PatchOptions& options) override {
        const bool skip = enabled && !options.accurate_load;
        sh4::set_idle_skip(skip);
        return skip;
    }
};

}  // namespace

std::unique_ptr<Patch> make_idle_skip_patch() {
    return std::make_unique<IdleSkip>();
}

}  // namespace dream::boot
