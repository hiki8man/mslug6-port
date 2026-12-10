#include <cstdio>

#include "aw/aw_machine.h"
#include "runtime/boot/patches/patch.h"

namespace dream::boot {
namespace {

class FastCartDma final : public Patch {
public:
    FastCartDma()
        : Patch({"fast_cart_dma", "patch.fast_cart_dma",
                 "Shorten cartridge DMA while keeping the asynchronous completion.", true}) {}

    bool configure(bool enabled, const PatchOptions& options) override {
        enabled_ = enabled && !options.accurate_load;
        return enabled_;
    }

    void on_machine_ready(System&, aw::Machine* machine) override {
        if (!machine)
            return;

        machine->set_fast_load(enabled_);
        if (enabled_)
            std::printf(
                "atomiswave: fast cart DMA enabled (pass --accurate-load for hardware speed)\n");
        else
            std::printf("atomiswave: accurate cart DMA (~7.4 MB/s)\n");
    }

private:
    bool enabled_ = false;
};

}  // namespace

std::unique_ptr<Patch> make_fast_cart_dma_patch() {
    return std::make_unique<FastCartDma>();
}

}  // namespace dream::boot
