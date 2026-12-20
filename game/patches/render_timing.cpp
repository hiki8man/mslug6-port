#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/abi.h"

#include "game/hooks/runtime.h"
#include "game/patches/registry.h"

namespace dream::mslug6::patches {
namespace {

constexpr std::uint32_t kTaskPool = 0x8c37276cu;
constexpr std::uint32_t kTaskSize = 0x230u;
constexpr std::uint32_t kTaReadyReturn = 0x8c0213ecu;
constexpr std::uint32_t kElapsedVBlanks = 0x8c386928u;
constexpr std::uint32_t kPreviousVBlanks = 0x8c38692cu;
constexpr std::uint32_t kScriptCursor = 0x8c3fb844u;
constexpr std::uint32_t kScene = 0x8c3fb93au;
constexpr std::uint32_t kRenderBusy = 0x8c37391cu;
constexpr std::uint32_t kDisplayedSlot = 0x8c37392cu;
constexpr std::uint32_t kAllocatedSlots = 0x8c372750u;
constexpr std::uint32_t kReleasingSlots = 0x8c37275cu;

class RenderTiming;
const RenderTiming* active = nullptr;

class RenderTiming final : public boot::Patch {
public:
    RenderTiming()
        : Patch({"render_timing", "patch.render_timing",
                 "Start late battle draws when ready and keep display swaps on VBlank.",
                 MenuOption::toggle(true), false}) {}

    ~RenderTiming() override {
        if (active == this)
            active = nullptr;
    }

    bool configure(int value, const boot::PatchOptions& options) override {
        const bool enable = value != 0 && options.atomiswave && options.game_id == "mslug6";
        active = enable ? this : nullptr;
        return enable;
    }
};

}  // namespace

bool start_late_render(const sh4::Ctx& c, Memory& m) {
    // At 0x8c022782 the scheduler has already selected a ready task (state 4).
    // R12 is the dispatch reason and R2 is the task's wait-for-VBlank flag.
    if (!active || c.r[12] != 0 || c.r[2] != 1)
        return false;

    // The TA callback passes the newly completed task in the caller's R14.
    // Check both saved PR and saved R14 so a queue walk cannot release a different task.
    const auto task = c.r[14];
    const auto sp = c.r[15];
    if (sp < 0x8c000000u || sp > 0x8cffffe8u || m.read32(sp + 4) != kTaReadyReturn ||
        m.read32(sp + 20) != task || task < kTaskPool || task >= kTaskPool + 8 * kTaskSize ||
        (task - kTaskPool) % kTaskSize != 0)
        return false;

    // Only the first missed opportunity of a two-VBlank update. All timing state
    // comes from guest RAM, including after a checkpoint restore.
    if (m.read8(kElapsedVBlanks) != 1 || m.read8(kElapsedVBlanks + 1) != 2 ||
        m.read8(kPreviousVBlanks) != 2)
        return false;
    const auto scene = m.read16(kScene);
    const auto script = m.read32(kScriptCursor);
    if ((scene != 0xff00u && scene != 0xff06u) || (script >> 16) != 0x8c30u)
        return false;

    // Limit the exception to a normal screen task and a free back buffer.
    // The original busy/slot checks still run, as does the separate state-6 swap.
    const auto target = m.read32(task + 0x28);
    if (m.read32(task + 8) != 1 || target >= 2 || m.read32(kDisplayedSlot) != (target ^ 1u) ||
        m.read32(kRenderBusy) != 0)
        return false;
    const auto occupied = m.read32(kAllocatedSlots) | m.read32(kReleasingSlots);
    return (occupied & (1u << target)) == 0;
}

std::unique_ptr<boot::Patch> make_render_timing_patch() {
    return std::make_unique<RenderTiming>();
}

}  // namespace dream::mslug6::patches
