#include "runtime/boot/arcade_settings.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/system.h"

#include "aw/aw_machine.h"

namespace dream::boot {
namespace {

using Group = ArcadeSettingGroup;

constexpr std::array kToggle{"arcade.off", "arcade.on"};
constexpr std::array kAreas{"arcade.japan", "arcade.north_america", "arcade.europe",
                            "arcade.other"};
constexpr std::array kLanguages{"arcade.japanese", "arcade.english"};
constexpr std::array kEntries{
    ArcadeSettingEntry{Group::Game, "arcade.violence", "arcade.now", 0, 1, 1, kToggle},
    ArcadeSettingEntry{Group::Game, "arcade.hero", "arcade.next_game", 1, 99},
    ArcadeSettingEntry{Group::Game, "arcade.difficulty", "arcade.next_game", 1, 8},
    ArcadeSettingEntry{
        Group::Game, "arcade.time", "arcade.next_game", 60, 90, 10, {}, "arcade.seconds"},
    ArcadeSettingEntry{Group::Game, "arcade.continue", "arcade.next_continue", 0, 1, 1, kToggle},
    ArcadeSettingEntry{Group::System, "arcade.area", "arcade.restart", 0, 3, 1, kAreas},
    ArcadeSettingEntry{Group::System, "arcade.language", "arcade.restart", 0, 1, 1, kLanguages},
    ArcadeSettingEntry{Group::System, "arcade.attract", "arcade.next_demo", 0, 1, 1, kToggle},
    ArcadeSettingEntry{Group::System, "arcade.volume", "arcade.now", 0, 15},
    ArcadeSettingEntry{Group::Coin, "arcade.free_play", "arcade.restart", 0, 1, 1, kToggle},
};

constexpr std::uint32_t kGameRecord = 0x8ce93444u;
constexpr std::uint32_t kGameRecordSize = 26;
constexpr std::uint32_t kGameSlotSize = 0x8cea1958u;
constexpr std::uint32_t kSystemRecord = 0x8ceb9eb4u;
constexpr std::uint32_t kSavedLanguage = kSystemRecord + 2;
constexpr std::uint32_t kCoinMode = 0x8ceb9d90u;
constexpr std::uint32_t kCoinModeConfig = 0x8ceb9d18u;
constexpr std::uint32_t kCoinBackup = 0xa0200120u;
constexpr std::uint32_t kLiveHero = 0x8c2ef834u;
constexpr std::uint32_t kLiveContinue = 0x8c2ef835u;
constexpr std::uint32_t kLiveDifficulty = 0x8c2ef836u;
constexpr std::uint32_t kLiveViolence = 0x8c2ef838u;
constexpr std::uint32_t kLivePlayTime = 0x8c386910u;
constexpr std::uint32_t kLiveDemoSound = 0x8c386911u;
constexpr std::uint32_t kG1Status = 0xa05f7418u;

struct Field {
    std::uint32_t address;
    std::uint32_t live = 0;
    int encoded_first = 0;
    int encoded_step = 1;
    std::uint32_t apply = 0;
};

// The TEST menus write these fields before calling their respective Save & Exit routines.
constexpr std::array kFields{
    Field{kGameRecord + 5, kLiveViolence},
    Field{kGameRecord, 0, 1},
    Field{kGameRecord + 2},
    Field{kGameRecord + 3},
    Field{kGameRecord + 1, kLiveContinue},
    Field{kSystemRecord + 1},
    Field{kSavedLanguage},
    Field{kSystemRecord, kLiveDemoSound, 1, -1},
    Field{kSystemRecord + 4, 0, 0, 1, 0x8c015148u},
    Field{kCoinBackup},
};
static_assert(kFields.size() == kEntries.size());

bool settings_loaded(Memory& memory) {
    return memory.read32(kGameSlotSize) == kGameRecordSize && memory.read8(kGameRecord) != 0;
}

// Settings I/O runs from VBlank. The firmware accesses devices and SRAM while it saves.
struct RestoreDeviceClock {
    bool& advancing;
    bool previous;
    ~RestoreDeviceClock() { advancing = previous; }
};

int read_setting(Memory& memory, std::size_t index) {
    const auto& field = kFields[index];
    const auto& entry = kEntries[index];
    const int code = memory.read8(field.address);
    if (entry.group == Group::Coin)
        return code == 1;
    // At startup Metal Slug 6 uses Japanese for 0 and English for all other BIOS language codes.
    if (field.address == kSavedLanguage)
        return code != 0;
    const int value = entry.first + (code - field.encoded_first) * field.encoded_step * entry.step;
    return value >= entry.first && value <= entry.last ? value : -1;
}

bool invoke(System& sys, std::uint32_t pc, std::uint32_t arg4, std::uint32_t arg5 = 0,
            std::uint32_t arg6 = 0) {
    const auto entry = sh4::find_function(pc, &sys.memory);
    if (!entry)
        return false;
    auto call = sys.ctx;
    call.next_event = std::numeric_limits<std::uint64_t>::max();
    call.r[4] = arg4;
    call.r[5] = arg5;
    call.r[6] = arg6;
    entry(call, sys.memory);
    return call.r[0] == 0;
}

bool save_coin_setting(System& sys, std::uint8_t value) {
    auto& memory = sys.memory;
    const auto previous = memory.read8(kCoinMode);
    const auto previous_config = memory.read8(kCoinModeConfig);
    memory.write8(kCoinMode, value);
    memory.write8(kCoinModeConfig, value);
    const bool saved = invoke(sys, 0x8c1e3452u, 0x120u);
    // Switching coin modes while a credit is in progress changes who can start or continue.
    memory.write8(kCoinMode, previous);
    memory.write8(kCoinModeConfig, previous_config);
    return saved;
}

bool save_setting(System& sys, const ArcadeSettingChange& change) {
    const auto& menu = kEntries[change.index];
    const auto& field = kFields[change.index];
    const auto raw = static_cast<std::uint8_t>(
        field.encoded_first + (change.value - menu.first) / menu.step * field.encoded_step);
    if (menu.group == Group::Coin)
        return save_coin_setting(sys, raw);

    auto& memory = sys.memory;
    const auto previous = memory.read8(field.address);
    memory.write8(field.address, raw);
    const bool saved = menu.group == Group::Game
                           ? invoke(sys, 0x8c1d70c0u, 1, kGameRecord, kGameRecordSize)
                           : invoke(sys, 0x8c1e31f6u, 0x240u);
    if (!saved) {
        memory.write8(field.address, previous);
        return false;
    }
    if (menu.group == Group::Game)
        invoke(sys, 0x8c1d7488u, 0);
    if (field.live)
        memory.write8(field.live, static_cast<std::uint8_t>(change.value));
    if (field.apply)
        invoke(sys, field.apply, raw);
    return true;
}

class Mslug6ArcadeSettings final : public ArcadeSettings {
public:
    std::span<const ArcadeSettingEntry> entries() const noexcept override { return kEntries; }
    void on_machine_ready(aw::Machine& machine) override { machine_ = &machine; }

    void request(ArcadeSettingChange change) override {
        if (change.index >= kEntries.size())
            return;
        const auto& menu = kEntries[change.index];
        if (change.value < menu.first || change.value > menu.last ||
            (change.value - menu.first) % menu.step != 0)
            return;
        const std::lock_guard lock(mutex_);
        pending_[change.index] = change;
    }

    std::span<const ArcadeSettingState> update(System& sys, bool stopping) override {
        const RestoreDeviceClock clock{sys.advancing_for_device,
                                       std::exchange(sys.advancing_for_device, true)};
        const auto previous = states_;
        if (settings_loaded(sys.memory)) {
            apply_pending(sys, stopping);
            for (std::size_t i = 0; i < states_.size(); ++i) {
                const int value = read_setting(sys.memory, i);
                if (states_[i].value != value && states_[i].revision == previous[i].revision)
                    states_[i].failed = false;
                states_[i].value = value;
            }
        }
        if (stopping) {
            const std::lock_guard lock(mutex_);
            for (auto& request : pending_) {
                if (request) {
                    std::fprintf(stderr, "mslug6: %s was not saved before exit\n",
                                 kEntries[request->index].label);
                    request.reset();
                }
            }
        }
        return states_ == previous ? std::span<const ArcadeSettingState>{} : states_;
    }

private:
    void apply_pending(System& sys, bool stopping) {
        const auto sp = sys.ctx.r[15];
        constexpr std::uint32_t kRamBase = 0x8c000000u;
        if (sp < kRamBase + 0x1000u || sp > kRamBase + mem::DcMemory::kRamSize || (sp & 3u) != 0)
            return;

        decltype(pending_) requests{};
        {
            const std::lock_guard lock(mutex_);
            if (std::ranges::none_of(pending_,
                                     [](const auto& request) { return request.has_value(); }))
                return;

            // The original writes wait for G1 to go idle. Retry at the next VBlank.
            if (!stopping && sys.memory.read8(kG1Status) != 0)
                return;
            pending_.swap(requests);
        }

        if (stopping && sys.memory.read8(kG1Status) != 0)
            sys.memory.write8(kG1Status, 0);

        bool changed = false;
        for (const auto& request : requests) {
            if (!request)
                continue;
            auto& state = states_[request->index];
            state.revision = request->revision;
            state.failed = !save_setting(sys, *request);
            changed |= !state.failed;
            if (state.failed)
                std::fprintf(stderr, "mslug6: could not save %s\n", kEntries[request->index].label);
        }
        if (changed && !machine_->save_sram()) {
            for (const auto& request : requests)
                if (request)
                    states_[request->index].failed = true;
        }
    }

    aw::Machine* machine_ = nullptr;
    std::mutex mutex_;
    std::array<std::optional<ArcadeSettingChange>, kEntries.size()> pending_{};
    std::array<ArcadeSettingState, kEntries.size()> states_{};
};

}  // namespace

void apply_mslug6_credit_rules(Memory& memory) {
    if (!settings_loaded(memory))
        return;
    for (const auto [source, target] :
         {std::pair{kGameRecord, kLiveHero}, std::pair{kGameRecord + 2, kLiveDifficulty},
          std::pair{kGameRecord + 3, kLivePlayTime}}) {
        const auto value = memory.read8(source);
        if (memory.read8(target) != value)
            memory.write8(target, value);
    }
}

std::unique_ptr<ArcadeSettings> make_mslug6_arcade_settings() {
    return std::make_unique<Mslug6ArcadeSettings>();
}

}  // namespace dream::boot
