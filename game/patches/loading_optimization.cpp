#include <array>
#include <cstdio>
#include <cstdlib>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/sh4/deferred_rte.h"
#include "dream/runtime/system.h"

#include "aw/aw_machine.h"
#include "game/hooks/runtime.h"
#include "game/patches/registry.h"
#include "native/system/return_path.h"
#include "patches/patch.h"

#ifdef MS6_EXTERNAL_AOT
#include <windows.h>
#endif

namespace dream::mslug6::patches {
namespace {

namespace sy = ::dream::native::system;

constexpr std::array<std::string_view, 3> kLegacyKeys{"fast_cart_dma", "idle_skip",
                                                      "warning_idle_return"};

// warning_idle.guard_idle_calls verifies and instruments all three callers
// before splitting the translation, for both offline and netplay builds.
constexpr sy::ReturnPath kIdleReturn{0x8c01c64eu, 0x8c037950u, 0x8c01c416u, 0x8c01c4e0u};

class LoadingOptimization;
LoadingOptimization* warning_patch = nullptr;

class LoadingOptimization final : public boot::Patch {
public:
    LoadingOptimization()
        : Patch({"loading_optimization", "patch.loading_optimization",
                 "Optimize cartridge DMA, idle thread yields, and same-task returns.",
                 MenuOption::toggle(true), false, kLegacyKeys}) {}

    ~LoadingOptimization() override { detach(); }

    bool configure(int value, const boot::PatchOptions& options) override {
        const bool enabled = value != 0 && options.atomiswave;
        fast_load_ = enabled && !options.accurate_load;
        sh4::set_idle_skip(fast_load_);
        guarded_return_ = enabled && options.game_id == "mslug6";
#ifdef MS6_EXTERNAL_AOT
        // Game ID alone cannot attest to a replacement core's call sites.
        const auto core = GetModuleHandleW(L"core.aot");
        core_verified_ = core && GetProcAddress(core, "ms6_guarded_idle_v1");
#endif
        trace_ = std::getenv("DREAM_MSLUG6_WARNING_TRACE") != nullptr;
        return fast_load_ || guarded_return_;
    }

    void on_machine_ready(System& sys, aw::Machine* machine) override {
        if (machine) {
            machine->set_fast_load(fast_load_);
            if (fast_load_)
                std::printf(
                    "atomiswave: fast cart DMA enabled (pass --accurate-load for hardware "
                    "speed)\n");
            else
                std::printf("atomiswave: accurate cart DMA (~7.4 MB/s)\n");
        }
        if (guarded_return_ || trace_) {
            warning_patch = this;
            sys_ = &sys;
        }
    }

    // The window thread creates the machine, but the binding belongs to the
    // simulation thread. Only the next dispatcher continuation sees it.
    void on_guest_vblank(System&) override { bind_return(); }

    void capture(Checkpoint& slot) override {
        // Preserve the original mode and countdown bytes. capture_dispatch
        // clears thread-local callbacks before our restore action runs.
        const auto mode =
            static_cast<std::uint8_t>((fast_load_ ? 1 : 0) | (guarded_return_ ? 2 : 0));
        slot.require(slot.value(mode) == mode);
        slot.keep(countdown_);
        slot.on_restore([this] { bind_return(); });
    }

    void set_countdown(bool active) {
        countdown_ = active;
        bind_return();
        if (trace_ && sys_)
            std::fprintf(stderr, "mslug6 warning: %s at VBlank %llu\n",
                         active ? "countdown start" : "countdown end",
                         static_cast<unsigned long long>(sys_->spg.frames()));
    }

    void on_run_stopped(System&) override {
        detach();
        if (trace_) {
            std::fprintf(stderr, "mslug6 warning: %llu idle returns deferred\n",
                         static_cast<unsigned long long>(warning_.hits()));
            std::fprintf(stderr, "mslug6 outside warning: %llu/%llu idle returns deferred\n",
                         static_cast<unsigned long long>(other_.hits()),
                         static_cast<unsigned long long>(other_.attempts()));
        }
    }

private:
    void bind_return() {
        if (!guarded_return_ || !core_verified_)
            return;
        auto& counts = countdown_ ? warning_ : other_;
        sy::register_return_path(kIdleReturn, trace_ ? &counts : nullptr);
    }

    void detach() {
        if (warning_patch == this) {
            if (guarded_return_)
                sy::unregister_return_path();
            warning_patch = nullptr;
        }
    }

    System* sys_ = nullptr;
    bool fast_load_ = false;
    bool guarded_return_ = false;
    bool core_verified_ = true;
    bool countdown_ = false;
    bool trace_ = false;
    sy::ReturnCounts warning_{}, other_{};
};

}  // namespace

void set_warning_countdown(bool active) {
    if (warning_patch)
        warning_patch->set_countdown(active);
}

std::unique_ptr<boot::Patch> make_loading_optimization_patch() {
    return std::make_unique<LoadingOptimization>();
}

}  // namespace dream::mslug6::patches
