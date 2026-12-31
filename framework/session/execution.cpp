#include "session/execution.h"

#include <array>
#include <stdexcept>

#include "session/boot_profile.h"
#include "session/game_profile.h"

namespace dream::session {

bool Execution::start(boot::BootMachine& machine, const boot::BootOptions& options,
                      const boot::BootProfile& profile, boot::Patches& patches,
                      const boot::GameProfile& game, std::unique_ptr<aw::Machine>& board,
                      std::optional<std::uint32_t> rtc_seconds, std::uint64_t prior_frames,
                      std::optional<std::uint32_t> negotiated_modules) {
    if (sdk_)
        throw std::logic_error("board already started");
    const auto check_policy = [&] {
        if (negotiated_modules && *negotiated_modules != native::sdk::module_overrides())
            throw std::runtime_error("SDK modules changed after netplay negotiation");
    };
    check_policy();
    sdk_.emplace(!options.no_native, game.set_native);
    check_policy();
    if (negotiated_modules && !native::is_enabled())
        throw std::runtime_error("native SDK disabled after netplay negotiation");
    if (!machine.init(options, profile, patches, game, board, rtc_seconds, prior_frames))
        return false;
    machine.sys.memory.spin_skip = options.spin_skip;
#ifdef DREAM_NETPLAY
    if (!negotiated_modules && !mem::WriteWatch::current()) {
        // Offline RAM never needs an undo copy. Share one read-only permission map
        // across local machines so existing AOT stores can skip the first-write helper.
        // A null map must remain conservative for unbound watches and netplay boots.
        static const auto direct = [] {
            std::array<std::uint8_t, mem::DcMemory::kRamSize / mem::WriteWatch::block> flags{};
            flags.fill(1);
            return flags;
        }();
        machine.sys.memory.set_history_ram_flags(direct.data());
    }
#endif
    return true;
}

TranslationWatch::TranslationWatch(boot::BootMachine& machine, const boot::BootProfile& profile,
                                   [[maybe_unused]] bool online) {
#ifdef DREAM_RUNTIME_INTERPRETER
    fallback_.attach(machine.sys, profile, machine.bytes, online);
#endif
    misses_.emplace(machine.sys, profile, machine.bytes);
}

}  // namespace dream::session
