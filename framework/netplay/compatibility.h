#pragma once

#include <cstdint>
#include <span>
#include <string_view>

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
    std::uint32_t game = 0, rules = 0, program_crc = 0, mode = 0;
    // With interpreter fallback, patches also covers the linked translation plan.
    std::uint64_t cartridge = 0, patches = 0;

    bool operator==(const Compatibility&) const = default;
};

Compatibility linked_compatibility(const boot::GameProfile& game, std::uint32_t game_revision,
                                   std::uint32_t rules_revision, std::uint32_t program_crc,
                                   std::span<const std::string_view> patches);
void verify_session_data(const boot::GameProfile& game, const translator::GameConfig& config,
                         const Compatibility& expected, std::span<const std::string_view> patches,
                         const rom::PreparedCartridge* prepared = nullptr);
void require_compatible(const Compatibility& local, const Compatibility& peer);

}  // namespace netplay
}  // namespace dream
