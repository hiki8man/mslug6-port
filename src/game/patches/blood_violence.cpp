#include <atomic>
#include <cstdio>
#include <limits>
#include <utility>

#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/system.h"

#include "aw/aw_machine.h"
#include "runtime/boot/patches/patch.h"

namespace dream::boot {
namespace {

constexpr std::uint32_t kLiveViolence = 0x8c2ef838u;
constexpr std::uint32_t kGameSettings = 0x8ce93444u;
constexpr std::uint32_t kSavedViolence = kGameSettings + 5;
constexpr std::uint32_t kGameSettingsSlot = 1;
constexpr std::uint32_t kGameSettingsSize = 26;
constexpr std::uint32_t kGameSettingsSlotSize = 0x8cea1958u;
constexpr std::uint32_t kWriteBackup = 0x8c1d70c0u;
constexpr std::uint32_t kRefreshBackupIndex = 0x8c1d7488u;
constexpr std::uint32_t kCartDmaStatus = 0xa05f7418u;

class BloodViolence final : public Patch {
public:
    BloodViolence()
        : Patch({"blood_violence", "patch.blood_violence",
                 "Uses the game's saved Violence setting.", true, true}) {}

    bool configure(bool, const PatchOptions& options) override {
        available_ = options.game_id == "mslug6" && options.atomiswave;
        return available_;
    }

    void on_machine_ready(System&, aw::Machine* machine) override { machine_ = machine; }

    void request_live_change(bool enabled) override {
        if (available_)
            pending_.store(enabled ? 1 : 0);
    }

    std::optional<bool> live_value(System& sys) const override {
        if (!available_)
            return std::nullopt;
        return sys.memory.read8(kLiveViolence) != 0;
    }

    void on_guest_vblank(System& sys) override { apply_pending(sys, /*stopped=*/false); }

    void on_run_stopped(System& sys) override {
        apply_pending(sys, /*stopped=*/true);
        if (pending_.exchange(-1) >= 0)
            std::fprintf(stderr,
                         "mslug6: Violence change could not be saved before restart or exit\n");
    }

private:
    void apply_pending(System& sys, bool stopped) {
        if (pending_.load() < 0 || !machine_)
            return;

        auto& memory = sys.memory;
        // The backup library and its slot table are initialised by the game, which then
        // loads the 26-byte settings record before applying it to the live game state.
        if (memory.read32(kGameSettingsSlotSize) != kGameSettingsSize ||
            memory.read8(kGameSettings) == 0)
            return;

        constexpr std::uint32_t kRamBase = 0x8c000000u;
        const auto sp = sys.ctx.r[15];
        if (sp < kRamBase + 0x1000u || sp > kRamBase + mem::DcMemory::kRamSize || (sp & 3u) != 0)
            return;
        const auto write_backup = sh4::find_function(kWriteBackup, &memory);
        const auto refresh_backup_index = sh4::find_function(kRefreshBackupIndex, &memory);
        if (!write_backup || !refresh_backup_index)
            return;

        // The guest's SRAM accessors wait for G1 to be idle. Check before calling them,
        // and prevent their MMIO accesses from re-entering the scheduler from VBlank.
        struct RestoreClockGuard {
            bool& flag;
            bool previous;
            ~RestoreClockGuard() { flag = previous; }
        } clock_guard{sys.advancing_for_device, std::exchange(sys.advancing_for_device, true)};
        if (memory.read8(kCartDmaStatus) != 0) {
            if (!stopped)
                return;
            // The guest has stopped. Cancel its remaining DMA as a board reset would.
            memory.write8(kCartDmaStatus, 0);
        }

        const auto requested = static_cast<std::uint8_t>(pending_.exchange(-1));
        const auto previous = memory.read8(kSavedViolence);
        memory.write8(kSavedViolence, requested);

        // Same record, checksum and index update as the guest's TEST save. The SRAM
        // writer is synchronous once G1 is idle. Leave the interrupted CPU state intact.
        auto call = sys.ctx;
        call.next_event = std::numeric_limits<std::uint64_t>::max();
        call.r[4] = kGameSettingsSlot;
        call.r[5] = kGameSettings;
        call.r[6] = kGameSettingsSize;
        write_backup(call, memory);
        if (call.r[0] != 0) {
            memory.write8(kSavedViolence, previous);
            std::fprintf(stderr, "mslug6: Violence backup write failed (0x%08x)\n", call.r[0]);
            return;
        }
        refresh_backup_index(call, memory);
        memory.write8(kLiveViolence, requested);
        machine_->save_sram();
    }

    bool available_ = false;
    aw::Machine* machine_ = nullptr;
    std::atomic<int> pending_{-1};
};

}  // namespace

std::unique_ptr<Patch> make_blood_violence_patch() {
    return std::make_unique<BloodViolence>();
}

}  // namespace dream::boot
