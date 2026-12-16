#include <array>
#include <cstdio>
#include <cstdlib>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/sh4/deferred_rte.h"
#include "dream/runtime/system.h"

#include "aw/aw_machine.h"
#include "game/hooks/runtime.h"
#include "game/patches/registry.h"
#include "patches/patch.h"

namespace dream::mslug6::patches {
namespace {

constexpr std::array<std::string_view, 3> kLegacyKeys{"fast_cart_dma", "idle_skip",
                                                      "warning_idle_return"};

constexpr std::uint32_t kIdleLoopResume = 0x8c01c64eu;
constexpr std::uint32_t kIdleThreadContext = 0x8c364aa0u;
constexpr std::uint32_t kRestoreTaskRte = 0x8c037950u;
constexpr std::uint32_t kYieldResume = 0x8c01c416u;
constexpr std::uint32_t kYieldCallerResume = 0x8c01c4e0u;
constexpr std::uint32_t kYieldStackBytes = 24;

class LoadingOptimization;
LoadingOptimization* warning_patch = nullptr;

class LoadingOptimization final : public boot::Patch {
public:
    LoadingOptimization()
        : Patch({"loading_optimization", "patch.loading_optimization",
                 "Optimize cartridge DMA, idle thread yields, and the boot warning countdown.",
                 MenuOption::toggle(true), false, kLegacyKeys}) {}

    ~LoadingOptimization() override {
        if (warning_patch == this)
            warning_patch = nullptr;
    }

    bool configure(int value, const boot::PatchOptions& options) override {
        const bool enabled = value != 0 && options.atomiswave;
        fast_load_ = enabled && !options.accurate_load;
        sh4::set_idle_skip(fast_load_);
        warning_return_ = enabled && options.game_id == "mslug6";
        trace_ = std::getenv("DREAM_MSLUG6_WARNING_TRACE") != nullptr;
        return fast_load_ || warning_return_;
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
        if (warning_return_ || trace_) {
            warning_patch = this;
            sys_ = &sys;
        }
    }

    void capture(Checkpoint& slot) override {
        const auto mode =
            static_cast<std::uint8_t>((fast_load_ ? 1 : 0) | (warning_return_ ? 2 : 0));
        slot.require(slot.value(mode) == mode);
        slot.keep(countdown_);
        slot.on_restore([this] { set_countdown(countdown_); });
    }

    void set_countdown(bool active) {
        countdown_ = active;
        sh4::set_deferred_rte(active && warning_return_
                                  ? sh4::DeferredRte{kIdleLoopResume, guard, this}
                                  : sh4::DeferredRte{});
        if (trace_ && sys_)
            std::fprintf(stderr, "mslug6 warning: %s at VBlank %llu\n",
                         active ? "countdown start" : "countdown end",
                         static_cast<unsigned long long>(sys_->spg.frames()));
    }

    void on_run_stopped(System&) override {
        sh4::set_deferred_rte({});
        if (trace_)
            std::fprintf(stderr, "mslug6 warning: %llu idle returns deferred\n",
                         static_cast<unsigned long long>(deferred_));
    }

private:
    static bool guard(void* patch, const sh4::Ctx& c, Memory& memory, std::uint32_t entry_sp) {
        const auto sp = c.r[15];
        // The guarded call chain only propagates a yield back to this idle thread's own stack.
        const bool same_task = c.pc == kRestoreTaskRte && c.spc == kYieldResume &&
                               c.pr == kYieldResume && c.gbr == kIdleThreadContext &&
                               sp >= 0x8c000000u && sp <= 0x8d000000u - kYieldStackBytes &&
                               sp + kYieldStackBytes == entry_sp &&
                               memory.read32(sp + 4u) == kYieldCallerResume &&
                               memory.read32(sp + 20u) == kIdleLoopResume;
        if (same_task)
            ++static_cast<LoadingOptimization*>(patch)->deferred_;
        return same_task;
    }

    System* sys_ = nullptr;
    bool fast_load_ = false;
    bool warning_return_ = false;
    bool countdown_ = false;
    bool trace_ = false;
    std::uint64_t deferred_ = 0;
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
