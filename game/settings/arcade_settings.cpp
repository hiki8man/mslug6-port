#include "game/settings/arcade_settings.h"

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
#include "game/hooks/runtime.h"

namespace dream::mslug6::settings {
namespace {

using Group = ArcadeSettingGroup;

constexpr std::array kLanguages{"arcade.japanese", "arcade.english"};
constexpr std::array kHudChoices{"arcade.hud_credits", "arcade.hud_difficulty", "arcade.hud_both",
                                 "arcade.hud_neither"};
constexpr std::uint8_t kShowDifficulty = 0x01u;
constexpr std::uint8_t kShowCredits = 0x02u;
constexpr std::uint8_t kHudFlagsMask = kShowCredits | kShowDifficulty;
constexpr std::array<std::uint8_t, kHudChoices.size()> kHudFlags{kShowCredits, kShowDifficulty,
                                                                 kHudFlagsMask, 0};
// Defaults are in menu units, before the game-specific record encoding below.
constexpr std::array kEntries{
    ArcadeSettingEntry{Group::Game, "arcade.hero", "arcade.next_game",
                       MenuOption::number(1, 99, 1, 3)},
    ArcadeSettingEntry{Group::Game, "arcade.difficulty", "arcade.next_game",
                       MenuOption::number(1, 8, 1, 4)},
    ArcadeSettingEntry{Group::Game, "arcade.time", "arcade.next_game",
                       MenuOption::number(60, 90, 10, 60, "arcade.seconds")},
    ArcadeSettingEntry{Group::Game, "arcade.continue", "arcade.next_continue",
                       MenuOption::toggle(true)},
    ArcadeSettingEntry{Group::Game, "arcade.violence", "arcade.now", MenuOption::toggle(false)},
    ArcadeSettingEntry{Group::Game, "arcade.show_credits_difficulty", "arcade.next_game",
                       MenuOption::choice(kHudChoices)},
    ArcadeSettingEntry{Group::System, "arcade.language", "arcade.restart",
                       MenuOption::choice(kLanguages, 1)},
    ArcadeSettingEntry{Group::System, "arcade.attract", "arcade.next_demo",
                       MenuOption::toggle(true)},
    ArcadeSettingEntry{Group::Coin, "arcade.free_play", "arcade.restart",
                       MenuOption::toggle(false)},
};

constexpr std::uint32_t kGameRecord = 0x8ce93444u;
constexpr std::uint32_t kGameRecordSize = 26;
constexpr std::uint32_t kSavedHudFlags = kGameRecord + 4;
constexpr std::uint32_t kGameSlotSize = 0x8cea1958u;
constexpr std::uint32_t kSystemRecord = 0x8ceb9eb4u;
constexpr std::uint32_t kSavedLanguage = kSystemRecord + 2;
constexpr std::uint32_t kCoinMode = 0x8ceb9d90u;
constexpr std::uint32_t kCoinModeConfig = 0x8ceb9d18u;
constexpr std::uint32_t kCoinBackup = 0xa0200120u;
constexpr std::uint32_t kLiveHero = 0x8c2ef834u;
constexpr std::uint32_t kLiveContinue = 0x8c2ef835u;
constexpr std::uint32_t kLiveDifficulty = 0x8c2ef836u;
constexpr std::uint32_t kLiveHudFlags = 0x8c2ef837u;
constexpr std::uint32_t kLiveViolence = 0x8c2ef838u;
constexpr std::uint32_t kLivePlayTime = 0x8c386910u;
constexpr std::uint32_t kLiveDemoSound = 0x8c386911u;
constexpr std::uint32_t kG1Status = 0xa05f7418u;

struct Field {
    std::uint32_t address;
    std::uint32_t live = 0;
    int encoded_first = 0;
    int encoded_step = 1;
    std::uint8_t mask = 0xffu;
};

// These fields use the game's saved records and original Save & Exit routines.
constexpr std::array kFields{
    Field{kGameRecord, 0, 1},
    Field{kGameRecord + 2},
    Field{kGameRecord + 3},
    Field{kGameRecord + 1, kLiveContinue},
    Field{kGameRecord + 5, kLiveViolence},
    Field{kSavedHudFlags, kLiveHudFlags, 0, 1, kHudFlagsMask},
    Field{kSavedLanguage},
    Field{kSystemRecord, kLiveDemoSound, 1, -1},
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
    const int code = memory.read8(field.address) & field.mask;
    if (entry.group == Group::Coin)
        return code == 1;
    // At startup Metal Slug 6 uses Japanese for 0 and English for all other BIOS language codes.
    if (field.address == kSavedLanguage)
        return code != 0;
    if (field.address == kSavedHudFlags)
        return static_cast<int>(std::ranges::find(kHudFlags, code) - kHudFlags.begin());
    const auto& option = entry.option;
    const int value =
        option.first + (code - field.encoded_first) * field.encoded_step * option.step;
    return option.accepts(value) ? value : -1;
}

std::uint8_t merge_field(std::uint8_t previous, std::uint8_t value, std::uint8_t mask) {
    return static_cast<std::uint8_t>((previous & ~mask) | (value & mask));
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
    const bool hud = field.address == kSavedHudFlags;
    const auto raw = hud ? kHudFlags[change.value]
                         : static_cast<std::uint8_t>(field.encoded_first +
                                                     (change.value - menu.option.first) /
                                                         menu.option.step * field.encoded_step);
    if (menu.group == Group::Coin)
        return save_coin_setting(sys, raw);

    auto& memory = sys.memory;
    const auto previous = memory.read8(field.address);
    memory.write8(field.address, merge_field(previous, raw, field.mask));
    const bool saved = menu.group == Group::Game
                           ? invoke(sys, 0x8c1d70c0u, 1, kGameRecord, kGameRecordSize)
                           : invoke(sys, 0x8c1e31f6u, 0x240u);
    if (!saved) {
        memory.write8(field.address, previous);
        return false;
    }
    if (menu.group == Group::Game)
        invoke(sys, 0x8c1d7488u, 0);
    if (field.live) {
        const auto live = hud ? raw : static_cast<std::uint8_t>(change.value);
        memory.write8(field.live, merge_field(memory.read8(field.live), live, field.mask));
    }
    return true;
}

class Mslug6ArcadeSettings final : public boot::ArcadeSettings {
public:
    std::span<const ArcadeSettingEntry> entries() const noexcept override { return kEntries; }
    void on_machine_ready(aw::Machine& machine) override { machine_ = &machine; }

    void request(ArcadeSettingChange change) override {
        if (change.index >= kEntries.size())
            return;
        if (!kEntries[change.index].option.accepts(change.value))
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

bool move_single_credit_counter(Memory& memory) {
    return (memory.read8(kLiveHudFlags) & kHudFlagsMask) == kHudFlagsMask;
}

void apply_credit_rules(Memory& memory) {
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

std::unique_ptr<boot::ArcadeSettings> make_arcade_settings() {
    return std::make_unique<Mslug6ArcadeSettings>();
}

}  // namespace dream::mslug6::settings
