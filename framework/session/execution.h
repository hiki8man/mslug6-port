#pragma once

#include <cstdint>
#include <memory>
#include <optional>

#include "dream/runtime/sdk.h"

#include "machine/machine.h"
#ifdef DREAM_RUNTIME_INTERPRETER
#include "session/fallback_report.h"
#endif
#include "session/miss_log.h"

namespace dream::session {

// Declare before the board. SDK counters cover all work until board teardown.
// A peer pins the negotiated policy. Local boots can freely select overrides.
class Execution {
public:
    bool start(boot::BootMachine& machine, const boot::BootOptions& options,
               const boot::BootProfile& profile, boot::Patches& patches,
               const boot::GameProfile& game, std::unique_ptr<aw::Machine>& board,
               std::optional<std::uint32_t> rtc_seconds, std::uint64_t prior_frames,
               std::optional<std::uint32_t> negotiated_modules = std::nullopt);

private:
    std::optional<native::sdk::Session> sdk_;
};

// Install after any local debugger. Restore nested observers in reverse
// order while both the original program bytes and the CPU still exist.
class TranslationWatch {
public:
    TranslationWatch(boot::BootMachine& machine, const boot::BootProfile& profile, bool online);

private:
#ifdef DREAM_RUNTIME_INTERPRETER
    boot::FallbackReport fallback_;
#endif
    std::optional<boot::TranslationMissLog> misses_;
};

}  // namespace dream::session
