#include <cstdio>
#include <stdexcept>

#include "dream/runtime/system.h"

#include "aw_project.h"
#include "game/hooks/runtime.h"
#include "game/netplay/profile.h"

namespace {
using dream::netplay::Load;
thread_local Load pending = Load::None;

constexpr std::string_view kSessionPatches[]{"maximum_brightness", "stage_2_boss_sky",
                                             "render_timing", "loading_optimization",
                                             "map_resource_preload"};
constexpr auto kGameRecord = 0x8ce93444u;
constexpr auto kSystemRecord = 0x8ceb9eb4u;
constexpr std::uint8_t kOther = 3;
constexpr std::uint8_t kEnglish = 1;
constexpr std::uint8_t kCreditsAndDifficulty = 0x03;  // LEVEL (bit 0) and CREDIT(S) (bit 1)

// Each guest runs on one simulation thread. Negotiated rules stay constant
// across rollback, independently of the guest's mutable settings records.
struct RoomRules {
    unsigned difficulty = 0;
    bool blood = true;
};
thread_local RoomRules rules;

// Keep these two values in protocol-2 order. Their defaults apply only to a match.
constexpr dream::netplay::RoomRule kRoomRules[]{
    {"difficulty", "arcade.difficulty", dream::MenuOption::number(1, 8, 1, 4)},
    {"blood", "arcade.violence", dream::MenuOption::toggle(true)},
};

void set_rules(const dream::netplay::RuleValues& values) {
    const auto difficulty = values[0];
    const bool blood = values[1] != 0;
    if (!kRoomRules[0].option.accepts(difficulty))
        throw std::invalid_argument("invalid MS6 room difficulty");
    rules = {difficulty, blood};
}

Load take_load() {
    const auto mark = pending;
    pending = Load::None;
    return mark;
}

bool safe_pause(std::uint32_t pc, std::uint32_t pr) noexcept {
    // The wait loop can span a second VBlank during heavy draws. Its back-edge is a
    // translated resume label, and this caller has no live host state to reconstruct.
    return pc == 0x8c05b3a4u && pr == 0x8c05b68eu;
}

}  // namespace

namespace dream::gen {
void apply_ms6_room_rules(Memory& m) {
    if (!rules.difficulty)
        return;
    // Start from the game's factory records. Override only the session fields
    // in work RAM before MS6 copies them into the live settings.
    m.write8(kSystemRecord + 1, kOther);
    m.write8(kSystemRecord + 2, kEnglish);
    m.write8(kGameRecord + 2, static_cast<std::uint8_t>(rules.difficulty - 1));
    m.write8(kGameRecord + 4, kCreditsAndDifficulty);
    m.write8(kGameRecord + 5, static_cast<std::uint8_t>(rules.blood));
}

void check_ms6_room_rules(Memory& m) {
    if (!rules.difficulty)
        return;
    // MS6 converts OTHER to area index 2 and ENGLISH to language index 0.
    const auto level = m.read8(0x8c2ef836u) + 1u;
    const auto blood = m.read8(0x8c2ef838u);
    if (m.read8(0x8c3868a6u) != 2 || m.read8(0x8c386913u) != 0 || level != rules.difficulty ||
        blood != static_cast<std::uint8_t>(rules.blood) ||
        !mslug6::settings::move_single_credit_counter(m))
        throw std::runtime_error("MS6 did not apply negotiated room settings");
    std::printf("mslug6 LAN rules: region=OTHER language=ENGLISH difficulty=%u blood=%s "
                "credits=on level=on\n",
                level, blood ? "on" : "off");
}

// The shared resource routine also runs inside level loads. Only its
// top-level title, mode-select and hard-ending callers start a new wait.
void observe_ms6_load(std::uint32_t entry, std::uint32_t caller) {
    if (entry == 0x8c1b6f26u && pending == Load::None) {
        if (caller == 0x8c1b6302u)
            pending = Load::BeginNoPrediction;
        if (caller == 0x8c1b8c62u || caller == 0x8c1c3e2au)
            pending = Load::Begin;
    } else if (entry == 0x8c069d3cu ||
               (entry == 0x8c0c901cu && (caller == 0x8c1b674cu || caller == 0x8c1b6726u))) {
        pending = Load::Begin;
    } else if (entry == 0x8c06a4b0u || (entry == 0x8c0d6ffcu && caller == 0x8c1b73acu)) {
        pending = Load::End;
    }
}
}  // namespace dream::gen

namespace game {
// The MS6 sprite uploader copies from r10 to the r9 store-queue address.
// This hint cannot affect correctness: History rechecks every 64 bytes.
dream::netplay::UploadProbe uploads(dream::System& sys) {
    return [&sys](std::uint32_t dest) -> std::optional<dream::netplay::Upload> {
        const auto& c = sys.ctx;
        if (c.pr != 0x8c03d150u || dest != (c.r[9] & 0x007fffffu) ||
            !dream::Memory::is_fast_ram(c.r[10]) || (c.r[12] != 128 && c.r[12] != 18432))
            return std::nullopt;
        return dream::netplay::Upload{c.r[10] & 0x00ffffffu, c.r[12]};
    };
}

dream::netplay::Adapter netplay_adapter() {
    // Bump independently for translated program changes and match rule changes.
    constexpr std::uint32_t game_revision = 1;
    constexpr std::uint32_t rules_revision = 1;
#ifdef AW_NETPLAY_PAYLOAD_CRC32
    constexpr std::uint32_t program_crc = AW_NETPLAY_PAYLOAD_CRC32;
#else
    // Source-only CI compiles the adapter without a linkable game.
    constexpr std::uint32_t program_crc = 0;
#endif
    const auto id = dream::netplay::linked_compatibility(
        dream::project::kProfile, game_revision, rules_revision, program_crc, kSessionPatches);
    dream::netplay::Adapter adapter;
    adapter.take_load = take_load;
    adapter.rules = kRoomRules;
    adapter.set_rules = set_rules;
    adapter.safe_pause = safe_pause;
    adapter.enabled_patches = kSessionPatches;
    adapter.compatibility = id;
    adapter.first_step = 1600;
    adapter.verification_step = 2400;
    adapter.crop_enabled = true;
    return adapter;
}
}  // namespace game
