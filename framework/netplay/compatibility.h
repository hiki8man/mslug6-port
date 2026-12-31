#pragma once

#include <cstdint>
#include <span>
#include <string_view>

#include "dream/runtime/sh4/execution_version.h"

namespace dream {
namespace boot {
struct GameProfile;
}
namespace rom {
struct PreparedCartridge;
}
namespace translator {
struct GameConfig;
}
namespace netplay {

// Fixed-width wire values, shared by the lobby and the cold-boot handshake.
// Bump protocol for wire/Gekko changes and core for simulation or checkpoint
// semantics. The game owns the revision of its translation and its rules.
struct Compatibility {
    std::uint32_t protocol = 2, core = 4;  // Guest netplay skips AICA mix/DSP output.
    std::uint32_t game = 0, rules = 0, program_crc = 0;
    // Older peers and traces supply zero for the timing byte. They already
    // compare the entire word, so this rejects mismatches in both directions.
    std::uint32_t mode = sh4::kExecutionVersion;
    // With interpreter fallback, patches also covers the linked translation plan.
    std::uint64_t cartridge = 0, patches = 0;

    constexpr std::uint32_t math_version() const noexcept { return mode >> 16; }
    constexpr std::uint32_t timing_version() const noexcept { return (mode >> 8) & 0xffu; }
    bool operator==(const Compatibility&) const = default;
};

// A replaceable core may predate this framework. Record its version at
// startup and enforce it only on entering netplay, leaving offline play alone.
void set_external_core_version(std::uint32_t version) noexcept;
void require_core_version();

Compatibility linked_compatibility(const boot::GameProfile& game, std::uint32_t game_revision,
                                   std::uint32_t rules_revision, std::uint32_t program_crc,
                                   std::span<const std::string_view> patches);
void verify_session_data(const boot::GameProfile& game, const translator::GameConfig& config,
                         const Compatibility& expected, std::span<const std::string_view> patches,
                         const rom::PreparedCartridge* prepared = nullptr);
void require_compatible(const Compatibility& local, const Compatibility& peer);

}  // namespace netplay
}  // namespace dream
