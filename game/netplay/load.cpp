#include "dream/runtime/system.h"

#include "netplay/adapter.h"

namespace {
using dream::netplay::Load;
thread_local Load pending = Load::None;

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

void apply_difficulty(dream::System& sys, unsigned level) {
    constexpr auto record = 0x8ce93444u;
    constexpr auto live = 0x8c2ef836u;
    auto& m = sys.memory;
    if (!level || m.read32(0x8cea1958u) != 26 || !m.read8(record))
        return;
    const auto value = static_cast<std::uint8_t>(level - 1);
    if (m.read8(record + 2) != value)
        m.write8(record + 2, value);
    if (m.read8(live) != value)
        m.write8(live, value);
}
}  // namespace

namespace dream::gen {
// The shared resource routine also runs inside level loads. Only its
// top-level title, mode-select and hard-ending callers start a new wait.
void observe_ms6_load(std::uint32_t entry, std::uint32_t caller) {
    if (entry == 0x8c1b6f26u && pending == Load::None) {
        if (caller == 0x8c1b6302u)
            pending = Load::Title;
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
dream::netplay::Adapter netplay_adapter() {
    return {take_load, apply_difficulty, safe_pause};
}
}  // namespace game
