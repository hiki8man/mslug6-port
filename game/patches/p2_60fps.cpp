#include "game/hooks/p2_60fps.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/system.h"

#include "game/patches/registry.h"
#include "game/patches/texture_groups.h"
#include "patches/patch.h"

namespace dream::mslug6::p2 {

namespace {
std::atomic<bool> g_enabled{false};
std::atomic<bool> g_combat_active{false};
}  // namespace

// Use function imports for external AOT cores, including 32-bit Windows.
bool enabled() noexcept {
    return g_enabled.load(std::memory_order_relaxed);
}
bool combat_active() noexcept {
    return g_combat_active.load(std::memory_order_relaxed);
}

namespace {

constexpr std::uint32_t kFlags38 = 0x8C386938u;
constexpr std::uint32_t kDebugMenuOpen = 0x8C3FC32Cu;
constexpr std::uint32_t kGamePaused = 0x8C3FC32Eu;
constexpr std::uint32_t kScrollMode = 0x8C3FB8DEu;
constexpr std::uint32_t kCameraAutoSpeed = 0x8C3FB90Cu;
constexpr std::uint32_t kSceneId = 0x8C3FB922u;
constexpr std::uint32_t kPendingArea = 0x8C3FB93Bu;  // FF once the scene task consumes the request
constexpr std::uint32_t kStageFlags = 0x8C3FB93Du;
constexpr std::uint8_t kEntryReleased = 0x04u;  // same ready bit as the guest's entry helper
constexpr std::uint32_t k1IntMask = 0x00020000u;
constexpr std::uint32_t kElapsedVBlanks = 0x8C386928u;
constexpr std::uint32_t kPreviousVBlanks = 0x8C38692Cu;
constexpr std::uint32_t kRenderBusy = 0x8C37391Cu;
// Kamui2 5-slot frame descriptor ring (0x8C37276C + i * 0x230, status word at +0x14):
//   3 = TA open, 4 = queued waiting for PVR render, 5 = actively rendering on PVR,
//   6 = render complete, 7 = displayed, 8 = idle/free.
constexpr std::uint32_t kKamuiSlotBase = 0x8C37276Cu;
constexpr std::uint32_t kKamuiSlotStride = 0x230u;
constexpr std::uint32_t kKamuiSlotCount = 5u;
constexpr std::uint32_t kKamuiSlotStatusOff = 0x14u;
constexpr std::uint32_t kLogicTick = 0x8C386946u;
constexpr std::uint32_t kCurTaskPtr = 0x8C3BC9E4u;
constexpr std::uint32_t kScratchVx = 0x8C3FB99Cu;
constexpr std::uint32_t kScratchVy = 0x8C3FB9A0u;

constexpr std::uint32_t kCamXKey = 0xFFFFFF01u;
constexpr std::uint32_t kCamYKey = 0xFFFFFF02u;
constexpr std::uint32_t kCamAutoKey = 0xFFFFFF03u;

inline bool is_ram(std::uint32_t addr) noexcept {
    return addr >= 0x8C000000u && addr <= 0x8CFFFFC0u && (addr & 3u) == 0u;
}

inline bool is_ram_u16(std::uint32_t addr) noexcept {
    return addr >= 0x8C000000u && addr <= 0x8CFFFFFEu && (addr & 1u) == 0u;
}

inline std::int32_t clamp_s32(std::int64_t v) noexcept {
    constexpr auto lo = static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::min());
    constexpr auto hi = static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max());
    return static_cast<std::int32_t>(std::clamp(v, lo, hi));
}

// Keep sprite arguments, never pointers into the previous frame's draw pool.
// Both guest submitters pass four registers and a 48-byte argument block.
// The task dispatcher resets the projection controls before each callback.
// The animation VM can override them for every individual submission.
constexpr std::uint32_t kProjection = 0x8cb2b7b4u;
using Projection = std::array<std::uint32_t, 4>;

Projection projection(Memory& m) {
    return {m.read32(kProjection), m.read32(kProjection + 4u), m.read32(kProjection + 8u),
            m.read16(kProjection + 12u)};
}

void set_projection(Memory& m, const Projection& params) {
    m.write32(kProjection, params[0]);
    m.write32(kProjection + 4u, params[1]);
    m.write32(kProjection + 8u, params[2]);
    m.write16(kProjection + 12u, static_cast<std::uint16_t>(params[3]));
}

struct ActorDraw {
    Projection params{};
    std::array<std::uint32_t, 4> regs{};
    std::array<std::uint32_t, 12> stack{};
    std::int32_t cam_x = 0, cam_y = 0;
};

struct ActorFrame {
    std::uint64_t step = 0;
    std::uint64_t idle_replay = 0;
    std::uint64_t contact_replay = 0;
    std::uint32_t contact_update = 0;
    std::uint32_t expected_action = 0;
    std::uint32_t setup_target = 0;
    std::uint64_t setup_due = 0;
    std::uint64_t contact_due = 0;
    std::uint32_t contact_site = 0;
    std::uint32_t group = 0;
    bool contact = false;
    std::uint32_t pos = 0;
    std::int32_t previous_x = 0, previous_y = 0;
    std::vector<ActorDraw> poses;
};

struct ActorResume {
    std::uint32_t task = 0, sp = 0;
    std::size_t index = 0;
    bool contact = false;
    Projection saved{};
};

struct State {
    std::uint64_t vblank = 0;
    // Only the unfinished half of the shared clock crosses an area handoff.
    // Per-task state, including the old parent's pose, must be discarded.
    bool scene_half_pending = false;
    enum class AnimationPass { Normal, Decide, ContactOnly } animation_pass = AnimationPass::Normal;
    std::uint32_t setup_pose = 0;
    std::uint32_t dispatch_task = 0;
    SweepKind sweep_kind = SweepKind::Velocity;
    std::uint32_t walk_pos = 0;
    std::int32_t walk_vx = 0;
    std::int32_t walk_dx = 0;
    struct PrivateClock {
        std::uint64_t step = ~0ull;
        bool half = false;
    };
    struct TaskClocks {
        struct AnimationSample {
            std::uint64_t step = 0;
            std::uint32_t field = 0;
            std::uint32_t site = 0;
            std::uint32_t value = 0;
        } animation_sample;
        struct VulcanLock {
            std::uint64_t next_step = 0;
            std::uint32_t work = 0;
        } vulcan_lock;
        std::uint64_t born = ~0ull;
        std::uint32_t entry = 0;
        bool short_init = false;
        bool projectile = false;
        bool setup_only = false;
        std::uint32_t deferred_motion = 0;
        std::uint64_t release_step = 0;
        std::uint32_t release_target = 0;
        std::uint32_t ground_test = 0;
        std::uint64_t ground_step = 0;
        std::uint64_t rearm_step = 0;
        std::uint32_t rearm_target = 0;
        std::uint32_t rearm_tail = 0;
        std::unordered_map<std::uint64_t, PrivateClock> fields;
    };
    // Task pool slots and work buffers are recycled independently. A clock
    // belongs to one allocation and one counter operation within that task.
    std::unordered_map<std::uint32_t, TaskClocks> private_clocks;
    // A projectile can outlive a native 2INT / experimental 1INT boundary.
    // Keep allocation identity separate from the per-mode fractional clocks.
    struct Flight {
        std::uint32_t entry;
        bool setup;
        std::uint32_t counted_owner = 0;
        std::uint32_t generation = 0;
    };
    std::unordered_map<std::uint32_t, Flight> flights;
    struct SlotCredit {
        std::uint32_t player = 0;
        std::uint32_t work = 0;
        std::uint32_t generation = 0;
        std::uint8_t limit = 0;
        std::uint8_t count = 0;
        std::uint64_t due = 0;
    };
    std::array<SlotCredit, 4> credits{};  // two players, up to two due steps
    bool native_actor_step = false;
    std::uint32_t actor = 0;
    ActorResume replay{};
    std::unordered_set<std::uint32_t> actor_children;
    std::unordered_map<std::uint32_t, ActorFrame> frames;
    std::unordered_set<std::uint32_t> sound_half_steps;
    struct ItemSteps {
        std::uint64_t step = 0;
        unsigned visited = 0;
        unsigned half = 0;
    };
    std::unordered_map<std::uint32_t, ItemSteps> item_steps;

    bool combat = false;
    bool need_drain = false;
    std::uint64_t last_wait_vb = ~0ull;
    std::uint8_t phase = 0;  // 0 = primary 30 Hz substep (tick_edge), 1 = secondary 60 Hz substep
    std::uint64_t logic_step_seq = 0;

    std::int32_t cam_dx_30hz = 0;
    std::int32_t cam_dy_30hz = 0;
    bool cam_dx_valid = false;
    bool cam_dy_valid = false;

    // Signed 1-bit remainder carry (-1, 0, +1) keyed by (guest_addr << 2) | axis.
    std::unordered_map<std::uint64_t, std::int8_t> carry;

    // The target and placement sequences write one or both axes immediately
    // before integration. Consume each annotation once, within that task step.
    struct Distance {
        std::uint32_t pos = 0;
        std::uint32_t value = 0;
    };
    std::array<Distance, 2> distances{};

    void forget_distances(std::uint32_t pos) noexcept {
        for (auto& d : distances)
            if (d.pos == pos)
                d = {};
    }

    // Per-pos air gravity cadence tracker (resets automatically whenever not in air on prev frame).
    struct AirGrav {
        std::uint64_t last_vb = 0;
        std::uint8_t parity = 0;
    };
    std::unordered_map<std::uint32_t, AirGrav> air_grav;
    std::unordered_map<std::uint32_t, std::uint64_t> fire_cancel_vb;

    // Stage 3 per-task generation, movement-order tracker, and per-(entity, gen, cb, group)
    // cadence.
    struct PhysCadence {
        std::uint64_t last_pass = 0;
        std::uint32_t gen = 0;
        std::uint32_t cb = 0;
        std::uint8_t substep = 0;  // 0 = primary substep, 1 = secondary substep
    };
    std::unordered_map<std::uint32_t, std::uint32_t> task_gen;
    struct ActionEntry {
        std::uint32_t owner, target;
    };
    struct Completion {
        std::uint32_t owner, site, animation, script;
        std::uint16_t action;
    };
    // Each record spans just one pair of adjacent passes. Task allocation
    // and teardown both invalidate a slot before it can be reused.
    std::unordered_map<std::uint32_t, ActionEntry> action_entries;
    std::unordered_map<std::uint32_t, std::uint32_t> open_polls;
    std::unordered_map<std::uint32_t, Completion> completions;

    void forget_action(std::uint32_t task) {
        open_polls.erase(task);
        action_entries.erase(task);
        completions.erase(task);
    }

    std::unordered_map<std::uint32_t, std::uint64_t> last_move_pass;  // keyed by task or pos addr
    std::unordered_map<std::uint64_t, PhysCadence> phys_cadence;  // keyed by (addr << 4) | group

    struct MotionWait {
        std::uint64_t step;
        std::uint32_t anim, wait, next, action, speed;
        std::int32_t left;
        bool half;
    };
    std::unordered_map<std::uint32_t, MotionWait> motion_waits;
    std::uint32_t motion_pos = 0;

    // A render drain can insert 30 Hz updates between the two halves
    // of a velocity step. Keep only a matching consecutive pre-move pair.
    struct PendingSweep {
        std::uint64_t step;
        std::uint32_t cb;
        std::uint32_t pos;
        std::int32_t velocity[2];
    };
    std::unordered_map<std::uint32_t, PendingSweep> sweeps;

    const PendingSweep* pending_sweep(std::uint32_t task, std::uint32_t cb,
                                      std::uint32_t pos) const {
        const auto it = sweeps.find(task);
        if (it == sweeps.end() || it->second.step + 1 != logic_step_seq || it->second.cb != cb ||
            it->second.pos != pos)
            return nullptr;
        return &it->second;
    }

    // VBlank can land inside a task, or two passes may share one VBlank.
    // A controller's pre/post writes and its integration use one dispatch clock.
    std::uint64_t motion_pass() const noexcept { return logic_step_seq; }

    std::uint8_t next_phys_substep(std::uint32_t entity_addr, std::uint32_t gen, std::uint32_t cb,
                                   std::uint8_t group) {
        const std::uint64_t key = (static_cast<std::uint64_t>(entity_addr) << 4) | (group & 0xFu);
        auto& st = phys_cadence[key];
        if (st.last_pass == motion_pass() && st.gen == gen && st.cb == cb)
            return st.substep;
        if (st.last_pass == 0 || motion_pass() > st.last_pass + 1u || st.gen != gen ||
            st.cb != cb) {
            st.last_pass = motion_pass();
            st.gen = gen;
            st.cb = cb;
            st.substep = 0u;
            return 0u;
        }
        st.last_pass = motion_pass();
        st.substep ^= 1u;
        return st.substep;
    }

    bool has_pending_steps() const noexcept {
        return !sweeps.empty() || !motion_waits.empty() || !sound_half_steps.empty() ||
               !item_steps.empty() || !private_clocks.empty();
    }

    bool needs_combat_reset() const noexcept {
        // The second drain wait can finish just before a real scene change.
        return combat || need_drain || phase != 0u || has_pending_steps();
    }

    void reset_combat_state() {
        animation_pass = AnimationPass::Normal;
        actor = 0;
        setup_pose = 0;
        dispatch_task = 0;
        private_clocks.clear();
        credits = {};
        replay = {};
        native_actor_step = false;
        frames.clear();
        actor_children.clear();
        open_polls.clear();
        action_entries.clear();
        completions.clear();
        distances = {};
        combat = false;
        need_drain = false;
        last_wait_vb = ~0ull;
        phase = 0;
        cam_dx_30hz = 0;
        cam_dy_30hz = 0;
        cam_dx_valid = false;
        cam_dy_valid = false;
        carry.clear();
        air_grav.clear();
        fire_cancel_vb.clear();
        last_move_pass.clear();
        phys_cadence.clear();
        sweeps.clear();
        sound_half_steps.clear();
        item_steps.clear();
        motion_waits.clear();
        motion_pos = 0;
        g_combat_active.store(false, std::memory_order_relaxed);
    }

    void reset_all() {
        vblank = 0;
        logic_step_seq = 0;
        scene_half_pending = false;
        task_gen.clear();
        flights.clear();
        reset_combat_state();
    }

    std::int32_t half_step(std::uint32_t key, std::uint8_t axis, std::int32_t v) {
        const std::uint64_t map_key = (static_cast<std::uint64_t>(key) << 2) | (axis & 3u);
        if (v == 0) {
            carry.erase(map_key);
            return 0;
        }
        auto& rem = carry[map_key];
        const std::int64_t total = static_cast<std::int64_t>(v) + static_cast<std::int64_t>(rem);
        const std::int64_t step = total / 2;  // truncates toward zero
        rem = static_cast<std::int8_t>(total - 2 * step);
        return clamp_s32(step);
    }

    std::int32_t position_delta(std::uint32_t pos, unsigned axis, std::int32_t v) {
        auto& d = distances[axis];
        if (d.pos == pos) {
            const bool exact = d.value == static_cast<std::uint32_t>(v);
            d = {};
            if (exact) {
                carry.erase((static_cast<std::uint64_t>(pos) << 2) | axis);
                return v;
            }
        }
        return half_step(pos, static_cast<std::uint8_t>(axis), v);
    }
};

State g;

// Only the shared active count is discrete. A hit, explosion or out-of-bounds
// exit still happens immediately. Never write to a recycled player workspace.
void settle_slots(Memory& m, bool flush = false) {
    for (auto& pending : g.credits) {
        if (!pending.count || (!flush && pending.due > g.logic_step_seq))
            continue;
        if (m.read32(pending.player + 0xb0u) == pending.work &&
            g.task_gen[pending.player] == pending.generation &&
            m.read8(pending.work + 0x52u) == pending.limit) {
            const auto used = m.read8(pending.work + 0x51u);
            if (used >= pending.count && used <= pending.limit)
                m.write8(pending.work + 0x51u, static_cast<std::uint8_t>(used - pending.count));
        }
        pending = {};
    }
}
TextureGroups textures;

}  // namespace

void capture_pending_textures(Checkpoint& slot) {
    if (enabled() || slot.reading())
        textures.capture(slot);
    // Never carry a one-step lock from the discarded timeline into a loaded game.
    if (enabled()) {
        slot.on_restore([] {
            for (auto& [_, task] : g.private_clocks)
                task.vulcan_lock = {};
        });
    }
}

void begin_texture_prepare(Memory& m) {
    if (!enabled() || !textures.protect || (m.read32(kFlags38) & k1IntMask))
        return;
    // A drain can already have cleared g.combat, while a previous frame is
    // still queued. Only status 4 precedes STARTRENDER; 5 already owns a copy.
    for (unsigned i = 0; i < kKamuiSlotCount; ++i) {
        if (m.read32(kKamuiSlotBase + i * kKamuiSlotStride + kKamuiSlotStatusOff) == 4) {
            textures.preserve(m);
            return;
        }
    }
}

void on_wait_target(sh4::Ctx& c, Memory& m) {
    if (!enabled())
        return;
    const std::uint32_t target_addr = c.r[15] + 19u;
    const std::uint8_t orig_target = m.read8(target_addr);
    const bool guest_1int = (m.read32(kFlags38) & k1IntMask) != 0;

    bool transferring = false;
    if (guest_1int || orig_target != 2u) {
        g.scene_half_pending = false;
    } else if (m.read8(kPendingArea) != 0xffu) {
        // The request can remain visible for several native waits. The
        // first reset clears phase, so do not overwrite a saved half.
        g.scene_half_pending |= g.phase != 0u;
        transferring = true;
    } else if (m.read8(kGamePaused) || m.read8(kDebugMenuOpen)) {
        // No task tick during a pause. Leave a live scene's clocks alone.
        return;
    }

    // Entry transitions use a local step counter and signal the parent to
    // start the timer and release players. Keep the original wait until that
    // handshake, including on a new scene. Native 1INT states are unchanged.
    if (guest_1int || transferring ||
        (orig_target == 2u && !(m.read8(kStageFlags) & kEntryReleased))) {
        settle_slots(m, true);
        if (g.needs_combat_reset())
            g.reset_combat_state();
        return;
    }

    // MS6 sets wait_target = 2 exclusively in 2INT combat states (state_val == 99 || 15).
    // Menus, boot, char select, and loading already set wait_target = 1 and stay native 60 Hz.
    if (orig_target == 2u) {
        // Consecutive half-steps may select the same one of two sprite banks.
        // Drain the queue after an overrun as before. An upload can precede the
        // wait, so begin_texture_prepare also protects references still in flight.
        const std::uint8_t evb = m.read8(kElapsedVBlanks);
        const std::uint8_t pvb = m.read8(kPreviousVBlanks);
        const bool same_vb_reentry = g.combat && (g.vblank == g.last_wait_vb);
        bool kamui_render_queued = m.read32(kRenderBusy) != 0u;
        for (std::uint32_t i = 0; i < kKamuiSlotCount && !kamui_render_queued; ++i) {
            const std::uint32_t st =
                m.read32(kKamuiSlotBase + i * kKamuiSlotStride + kKamuiSlotStatusOff);
            if (st == 4u || st == 5u)
                kamui_render_queued = true;
        }

        if (evb >= 1u || pvb > 2u || same_vb_reentry || kamui_render_queued) {
            g.need_drain = true;
            g.last_wait_vb = g.vblank;
            if (g.combat) {
                g.combat = false;
                g_combat_active.store(false, std::memory_order_relaxed);
            }
            return;
        }
        if (g.need_drain || (!g.combat && pvb != 2u)) {
            g.need_drain = false;
            g.last_wait_vb = g.vblank;
            if (g.combat) {
                g.combat = false;
                g_combat_active.store(false, std::memory_order_relaxed);
            }
            return;
        }

        m.write8(target_addr, 1u);
        g.last_wait_vb = g.vblank;
        if (!g.combat) {
            g.combat = true;
            g.open_polls.clear();
            g.action_entries.clear();
            g.completions.clear();
            // A fresh scene starts at phase 0. Each native 2INT pass during a
            // drain advances a whole tick, leaving the half-tick remainder
            // unchanged. Resume the pair so counters and tick_edge() agree.
            if (g.scene_half_pending) {
                // The first new half completes the interrupted pair. The
                // dispatcher and the animation sampler then see the same edge.
                g.phase = 1u;
                g.scene_half_pending = false;
            }
            for (const auto& [task, flight] : g.flights) {
                // All previous native passes counted whole ticks. Start
                // the next pair here, including after a render drain.
                auto& clock = g.private_clocks[task];
                clock.entry = flight.entry;
                clock.projectile = true;
                clock.setup_only = flight.setup && m.read32(task + 8u) == flight.entry;
                clock.born = g.logic_step_seq;
                clock.ground_test = clock.rearm_target = clock.release_target = 0;
            }
            g.cam_dx_valid = false;
            g.cam_dy_valid = false;
            g.carry.clear();
            g.air_grav.clear();
            g.fire_cancel_vb.clear();
            g.last_move_pass.clear();
            g.phys_cadence.clear();
            g_combat_active.store(true, std::memory_order_relaxed);
        }
    } else if (g.needs_combat_reset()) {
        settle_slots(m, true);
        g.reset_combat_state();
    }
}

bool track_task_steps() noexcept {
    // Keep the sequence continuous through full-speed entry and render drains.
    return enabled();
}

void on_logic_step_after_tick(sh4::Ctx& c, Memory& m) {
    // At 0x8c05b98a, r2 holds the live main-task +0xB0 workspace (e.g. 0x8C3D38F0),
    // and the game has just incremented both u16 0x8C386946 and u16 *(r2 + 8).
    const std::uint32_t tick2_addr = c.r[2] + 8u;
    ++g.logic_step_seq;
    settle_slots(m);
    g.distances = {};

    if (g.combat) {
        g.phase ^= 1u;
        if (g.phase == 0u) {
            g.open_polls.clear();
            g.action_entries.clear();
        } else {
            g.completions.clear();
        }
        if (g.phase == 1u) {
            // Keep both the primary counter (0x8C386946) and live secondary counter (*(r2 + 8))
            // on original 30 Hz cadence without touching the RNG table at 0x8C38694A..0x8C3869B6.
            const auto t1 = static_cast<std::uint16_t>(m.read16(kLogicTick) - 1u);
            m.write16(kLogicTick, t1);
            if (is_ram_u16(tick2_addr)) {
                const auto t2 = static_cast<std::uint16_t>(m.read16(tick2_addr) - 1u);
                m.write16(tick2_addr, t2);
            }
        }
    }
}

void on_task_create_post(sh4::Ctx& c, Memory& m) {
    const std::uint32_t task = c.r[0];
    g.flights.erase(task);
    g.private_clocks.erase(task);
    if (g.combat && is_ram(task)) {
        auto& clocks = g.private_clocks[task];
        clocks.born = g.logic_step_seq;
        clocks.entry = m.read32(task + 8u);
    }
    g.frames.erase(task);
    if (g.actor && is_ram(task))
        g.actor_children.insert(task);
    else
        g.actor_children.erase(task);
    g.forget_action(task);
    if (is_ram(task)) {
        ++g.task_gen[task];
        g.sweeps.erase(task);
        g.motion_waits.erase(task);
        g.sound_half_steps.erase(task);
        g.item_steps.erase(task);
        g.last_move_pass.erase(task);
        g.carry.erase((static_cast<std::uint64_t>(task) << 2) | 0u);
        g.carry.erase((static_cast<std::uint64_t>(task) << 2) | 1u);
        g.carry.erase((static_cast<std::uint64_t>(task) << 2) | 2u);
        const std::uint32_t pos = m.read32(task + 0x88u);
        if (is_ram(pos)) {
            g.forget_distances(pos);
            g.last_move_pass.erase(pos);
            g.carry.erase((static_cast<std::uint64_t>(pos) << 2) | 0u);
            g.carry.erase((static_cast<std::uint64_t>(pos) << 2) | 1u);
        }
    }
}

void on_task_destroy_pre(sh4::Ctx& c, Memory& m) {
    const std::uint32_t task = c.r[4];
    g.flights.erase(task);
    if (g.setup_pose == task)
        g.setup_pose = 0;
    g.private_clocks.erase(task);
    g.frames.erase(task);
    g.actor_children.erase(task);
    g.forget_action(task);
    if (is_ram(task)) {
        ++g.task_gen[task];
        g.sweeps.erase(task);
        g.motion_waits.erase(task);
        g.sound_half_steps.erase(task);
        g.item_steps.erase(task);
        g.last_move_pass.erase(task);
        g.carry.erase((static_cast<std::uint64_t>(task) << 2) | 0u);
        g.carry.erase((static_cast<std::uint64_t>(task) << 2) | 1u);
        g.carry.erase((static_cast<std::uint64_t>(task) << 2) | 2u);
        const std::uint32_t pos = m.read32(task + 0x88u);
        if (is_ram(pos)) {
            g.forget_distances(pos);
            g.last_move_pass.erase(pos);
            g.carry.erase((static_cast<std::uint64_t>(pos) << 2) | 0u);
            g.carry.erase((static_cast<std::uint64_t>(pos) << 2) | 1u);
        }
    }
}

bool phys_73ab0_allow(Memory& m, std::uint32_t task, std::uint32_t, std::uint32_t) {
    const std::uint32_t cb = is_ram(task) ? m.read32(task + 8u) : 0u;
    const std::uint32_t gen = is_ram(task) ? g.task_gen[task] : 0u;
    const std::uint8_t substep = g.combat ? g.next_phys_substep(task, gen, cb, 1u) : 0u;
    const bool allow = !g.combat || (substep == 0u);
    return allow;
}

bool phys_741b0_mode8_skip(Memory& m, std::uint32_t task) {
    const std::uint32_t cb = is_ram(task) ? m.read32(task + 8u) : 0u;
    const std::uint32_t pos = is_ram(task) ? m.read32(task + 0x88u) : 0u;
    const std::uint32_t gen = is_ram(task) ? g.task_gen[task] : 0u;
    const std::uint8_t substep = g.combat ? g.next_phys_substep(task, gen, cb, 2u) : 0u;
    const bool skip = g.combat && (substep == 1u) && is_ram(pos);
    if (skip) {
        const std::uint32_t cur_vx = m.read32(pos + 8u);
        const std::uint32_t cur_vy = m.read32(pos + 12u);
        m.write32(kScratchVx, cur_vx);
        m.write32(kScratchVy, cur_vy);
        return true;
    }
    return false;
}

bool phys_inline_accel_allow(Memory& m, std::uint32_t, std::uint8_t kind, std::uint32_t,
                             std::uint32_t pos_addr, std::uint32_t) {
    const std::uint32_t cur_task = m.read32(kCurTaskPtr);
    const std::uint32_t cb = is_ram(cur_task) ? m.read32(cur_task + 8u) : 0u;
    const bool owns_pos =
        (pos_addr == 0u) || (is_ram(cur_task) && m.read32(cur_task + 0x88u) == pos_addr);
    const std::uint32_t key_addr = owns_pos ? cur_task : pos_addr;
    const std::uint32_t gen = owns_pos ? g.task_gen[cur_task] : 0u;

    // Runtime execution-order classification: if this entity already ran move_72510 or move_d21c
    // on the current pass, this write is POST-MOVE (apply on substep 1 after both half-steps);
    // otherwise it is PRE-MOVE (apply on substep 0 so both half-steps use v + a).
    bool post_move = (kind == 4u);
    if (!post_move && g.combat) {
        if (auto it = g.last_move_pass.find(key_addr);
            it != g.last_move_pass.end() && it->second == g.motion_pass())
            post_move = true;
        else if (pos_addr != 0u) {
            if (auto it2 = g.last_move_pass.find(pos_addr);
                it2 != g.last_move_pass.end() && it2->second == g.motion_pass())
                post_move = true;
        }
    }

    // Stage 3D unifies inline cadence into two groups (3 = pre-move, 4 = post-move) so X and Y
    // axes of the same entity stay in exact lockstep even when they use different SH-4 shift/load
    // idioms (e.g. vx via shad(-5) and vy via shar(3) in fn_8c08cb40).
    const std::uint8_t group = post_move ? 4u : 3u;
    std::uint8_t substep = g.combat ? g.next_phys_substep(key_addr, gen, cb, group) : 0u;
    if (g.combat && group == 3u && owns_pos && substep == 0u &&
        g.pending_sweep(cur_task, cb, pos_addr)) {
        // Complete the previous half before applying the next acceleration.
        substep = 1u;
        g.phys_cadence[(static_cast<std::uint64_t>(cur_task) << 4) | 3u].substep = substep;
    }
    const bool allow = !g.combat || (post_move ? (substep == 1u) : (substep == 0u));

    return allow;
}

bool phys_post_lifetime_allow(Memory& m, std::uint32_t, std::uint32_t task) {
    if (!g.combat)
        return true;
    const std::uint32_t cb = is_ram(task) ? m.read32(task + 8u) : 0u;
    const std::uint32_t gen = is_ram(task) ? g.task_gen[task] : 0u;
    // Matches post-move group used by fn_8c152b48/fn_8c152c78 accel on the same VBlank.
    const std::uint8_t grp = 4u;
    const std::uint8_t substep = g.next_phys_substep(task, gen, cb, grp);
    return substep == 1u;
}

void phys_force_post_substep1(Memory& m, std::uint32_t task) {
    if (!g.combat || !is_ram(task))
        return;
    const std::uint32_t cb = m.read32(task + 8u);
    const std::uint32_t gen = g.task_gen[task];
    const std::uint64_t key = (static_cast<std::uint64_t>(task) << 4) | 4u;
    auto& st = g.phys_cadence[key];
    st.last_pass = g.motion_pass();
    st.gen = gen;
    st.cb = cb;
    st.substep = 1u;
}

bool phys_post_step_allow(Memory& m, std::uint32_t task) {
    if (!g.combat || !is_ram(task))
        return true;
    const std::uint32_t cb = m.read32(task + 8u);
    const std::uint32_t gen = g.task_gen[task];
    return g.next_phys_substep(task, gen, cb, 4u) == 1u;
}

std::uint32_t spin_half_step(std::uint32_t task, std::uint32_t raw_spin) {
    if (!g.combat)
        return raw_spin;
    return static_cast<std::uint32_t>(g.half_step(task, 2u, static_cast<std::int32_t>(raw_spin)));
}

void on_logic_tick_reset() noexcept {
    g.scene_half_pending = false;
    g.item_steps.clear();
    g.open_polls.clear();
    g.action_entries.clear();
    g.completions.clear();
    if (g.combat)
        g.phase = 1u;  // Next logic step flips to 0 (tick_edge = true) cleanly after reset to 0.
}

bool tick_edge() noexcept {
    return !g.combat || g.phase == 0u;
}

bool skip_30hz_event() noexcept {
    return !tick_edge();
}

bool skip_probability_poll() noexcept {
    return !tick_edge();
}

// Only the speed draw is paired. The animation VM, parent tracking and exit
// checks still run on both passes. Creation/recycling discards the task clock.
bool reuse_animation_sample(sh4::Ctx& c, std::uint32_t task, std::uint32_t field,
                            std::uint32_t site) {
    if (!g.combat || !g.phase || task != g.dispatch_task)
        return false;
    const auto it = g.private_clocks.find(task);
    if (it == g.private_clocks.end())
        return false;
    const auto& sample = it->second.animation_sample;
    if (sample.step + 1 != g.logic_step_seq || sample.field != field || sample.site != site)
        return false;
    c.r[0] = sample.value;
    return true;
}

void remember_animation_sample(const sh4::Ctx& c, std::uint32_t task, std::uint32_t field,
                               std::uint32_t site) {
    // A trailing half can immediately follow the final full 2INT step at
    // entry or after a render drain. Seed it from that step as well.
    if (tick_edge() && task == g.dispatch_task && is_ram(task) && is_ram_u16(field))
        g.private_clocks[task].animation_sample = {g.logic_step_seq, field, site, c.r[0]};
}

namespace {
constexpr std::uint32_t kSceneCamera = 0x8c3f56b0u;

std::int32_t camera_pixel(Memory& m, unsigned offset) {
    return static_cast<std::int32_t>(m.read32(kSceneCamera + offset)) >> 16;
}

bool uses_actor_clock(std::uint32_t group) {
    // The allocator propagates the object family to the pose, script and
    // attachment tasks. Do not split a parent transform across clock domains.
    // Limit this trial to the upper actor bank in the object factory
    // (8c30df58). The next bank, including items and scene control, keeps
    // its own clock. Neither the stage number nor a callback PC is a key.
    return group >= 0xa0u && group < 0xb8u;
}

bool follows_actor_clock(Memory& m, std::uint32_t task, std::uint32_t group) {
    if (group)
        return uses_actor_clock(group);
    if (g.actor_children.contains(task))
        return true;
    // The scene task can allocate an attachment on behalf of an actor.
    // Consult the guest parent after setup, once the factory has set its
    // actual group. A child with its own group always keeps its own clock.
    const auto parent = m.read32(task + 0x14u);
    return parent != task && is_ram(parent) && uses_actor_clock(m.read16(parent + 4u));
}

void hold_history(Memory& m, std::uint32_t pos) {
    // Match the previous-position latch of 06d0ee. Parity alternates even
    // when the actor is held. Otherwise the next update sees a two-step delta.
    const auto parity = m.read8(0x8c3fb990u);
    if (is_ram(pos) && m.read8(pos + 36u) != parity) {
        m.write32(pos + 28u, m.read32(pos + 20u));
        m.write32(pos + 32u, m.read32(pos + 24u));
        m.write8(pos + 36u, parity);
    }
}
}  // namespace

bool hold_fade_step() noexcept {
    // 05b75a closes the current pass. Keep the completion signal in phase
    // with the tasks that observe it, before 05b98a opens the next pass.
    return !tick_edge();
}

void mark_projectile(Memory& m, std::uint32_t task, std::uint32_t entry, bool setup) {
    if (is_ram(task)) {
        auto& flight = g.flights[task];
        flight = {entry, setup};
        // An empty magazine switches to unlimited fire before its last
        // rounds have returned their slots. Only preserve actual credits.
        const auto owner = g.dispatch_task;
        if (is_ram(owner) && owner <= 0x8cffff4cu) {
            const auto data = m.read32(owner + 0xb0u);
            if (is_ram(data) && data <= 0x8cffffacu && m.read8(data + 0x52u) != 0xffu &&
                m.read8(data + 0x51u)) {
                flight.counted_owner = owner;
                flight.generation = g.task_gen[owner];
            }
        }
    }
    if (!g.combat)
        return;
    const auto it = g.private_clocks.find(task);
    if (it == g.private_clocks.end() || it->second.born != g.logic_step_seq ||
        it->second.entry != entry)
        return;
    it->second.projectile = true;
    it->second.setup_only = setup;
}

void note_release_handoff(std::uint32_t task, std::uint32_t target) {
    if (task != g.dispatch_task)
        return;
    const auto it = g.private_clocks.find(task);
    if (it != g.private_clocks.end() && it->second.projectile) {
        it->second.release_step = g.logic_step_seq + 1;
        it->second.release_target = target;
    }
}

bool queue_slot_return(Memory& m, std::uint32_t player, std::uint32_t data) {
    if (!g.combat || !is_ram(player) || !is_ram(data))
        return false;
    const auto it = g.private_clocks.find(g.dispatch_task);
    if (it == g.private_clocks.end() || !it->second.projectile)
        return false;
    const auto& clock = it->second;
    // Contact remains immediate. A separate release state belongs to
    // the tick after the contact tick, even if contact was on its first half.
    const bool first_half = (g.logic_step_seq - clock.born) & 1u;
    if (!first_half && !(clock.release_step == g.logic_step_seq &&
                         clock.release_target == m.read32(g.dispatch_task + 8u)))
        return false;
    const auto due = g.logic_step_seq + (first_half ? 1u : 2u);
    const auto limit = m.read8(data + 0x52u);
    const auto used = m.read8(data + 0x51u);
    if (!used || used > limit || m.read32(player + 0xb0u) != data)
        return false;
    if (limit == 0xffu) {
        const auto flight = g.flights.find(g.dispatch_task);
        if (flight == g.flights.end() || flight->second.counted_owner != player ||
            flight->second.generation != g.task_gen[player])
            return false;
    }
    for (auto& pending : g.credits) {
        if (!pending.count)
            pending = {player, data, g.task_gen[player], limit, 0, due};
        if (pending.due == due && pending.player == player && pending.work == data &&
            pending.generation == g.task_gen[player] && pending.limit == limit &&
            pending.count < used) {
            ++pending.count;
            return true;
        }
    }
    return false;
}

bool landing_event(Memory& m, std::uint32_t owner, std::uint32_t site, bool hit) {
    if (!g.combat)
        return hit;
    const auto it = g.private_clocks.find(g.dispatch_task);
    if (it == g.private_clocks.end() || !it->second.projectile ||
        m.read32(g.dispatch_task + 8u) != owner)
        return hit;
    // Keep the terrain solver and the subsequent attack test live. Latch
    // only the decision to change actions, including a one-pass contact.
    auto& clock = it->second;
    if ((g.logic_step_seq - clock.born) & 1u) {
        if (hit) {
            clock.ground_test = site;
            clock.ground_step = g.logic_step_seq;
        }
        return false;
    }
    const bool pending = clock.ground_test == site && clock.ground_step + 1 == g.logic_step_seq;
    clock.ground_test = 0;
    return hit || pending;
}

bool hold_velocity_feedback(std::uint32_t task) {
    if (!g.combat || task != g.dispatch_task)
        return false;
    const auto it = g.private_clocks.find(task);
    return it != g.private_clocks.end() && it->second.projectile &&
           ((g.logic_step_seq - it->second.born) & 1u) == 0u;
}

void note_rearm(std::uint32_t task, std::uint32_t target, std::uint32_t tail) {
    if (!g.combat || task != g.dispatch_task)
        return;
    const auto it = g.private_clocks.find(task);
    if (it == g.private_clocks.end() || !it->second.projectile ||
        it->second.rearm_step == g.logic_step_seq)
        return;
    auto& clock = it->second;
    clock.rearm_step = g.logic_step_seq + 1;
    clock.rearm_target = target;
    clock.rearm_tail = tail;
}

void capture_setup_pose(std::uint32_t task, std::uint32_t target) {
    if (!g.combat || task != g.dispatch_task || !is_ram(task))
        return;
    // Only the successor is a stationary, one-shot random setup. Its
    // predecessor runs all motion and hit tests, including on the half tick.
    auto& frame = g.frames[task];
    frame.setup_target = target;
    // In ordered mode the first visit in a pair owns its decision. The
    // successor runs at the start of the next pair, never on the same pair.
    frame.setup_due = g.logic_step_seq + 1u + g.phase;
    frame.contact = false;
    frame.pos = 0;
    frame.poses.clear();
    g.setup_pose = task;
}

bool commit_setup_contact(std::uint32_t site, bool hit) {
    if (!g.setup_pose || g.setup_pose != g.dispatch_task)
        return hit;
    auto& frame = g.frames.at(g.setup_pose);
    if (!tick_edge()) {
        frame.contact_due = hit ? g.logic_step_seq + 1 : 0;
        frame.contact_site = site;
        return false;
    }
    // Let the outgoing animation finish first. The game tests contact
    // after that decision, and can replace its chosen next callback.
    const bool pending = frame.contact_due == g.logic_step_seq && frame.contact_site == site;
    frame.contact_due = 0;
    return pending || hit;
}

bool hold_ordered_transition() noexcept {
    return !tick_edge();
}

bool repeat_contact_only() noexcept {
    return g.animation_pass == State::AnimationPass::ContactOnly;
}

bool full_animation_step() noexcept {
    return g.animation_pass == State::AnimationPass::Decide;
}

bool begin_actor_step(sh4::Ctx& c, Memory& m, Decision decision) {
    const auto task = c.r[4];
    g.dispatch_task = task;
    g.walk_pos = 0;
    g.sweep_kind = SweepKind::Velocity;
    g.setup_pose = 0;
    g.animation_pass = State::AnimationPass::Normal;
    if (g.combat) {
        auto it = g.frames.find(task);
        if (it != g.frames.end() && it->second.setup_target) {
            auto& frame = it->second;
            if (frame.setup_target == c.r[1] && g.logic_step_seq < frame.setup_due) {
                hold_history(m, m.read32(task + 0x88u));
                g.replay = {task, c.r[15], 0, frame.contact, projection(m)};
                c.pr = 0x8c05f3d0u;
                return true;
            }
            frame.setup_target = 0;
        }
    }
    if (g.combat) {
        const auto it = g.private_clocks.find(task);
        if (it != g.private_clocks.end() && it->second.setup_only) {
            auto& clock = it->second;
            if (clock.born + 1 == g.logic_step_seq && c.r[1] == clock.entry && !g.phase)
                return true;
            if (clock.born + 2 == g.logic_step_seq && clock.deferred_motion &&
                c.r[1] == clock.deferred_motion)
                return true;
        }
    }
    if (!is_ram(task))
        return false;
    const auto group = m.read16(task + 4u);
    const bool actor_clock = follows_actor_clock(m, task, group);
    bool ordered_idle = false;
    bool repeat_idle = false;
    // A paired idle/launch decision must not run an attachment ahead of
    // its parent. The whole actor family starts on the same full step.
    if (g.combat && !actor_clock) {
        // A pure decision has no live collision/poll work. For a contact
        // state, tick the VM once but keep running its pose and tests twice.
        if (g.phase) {
            if (decision.kind == Decision::Idle) {
                g.frames[task].idle_replay = g.logic_step_seq + 1;
                ordered_idle = true;
            } else if (decision.kind == Decision::Contact) {
                auto& frame = g.frames[task];
                frame.contact_replay = g.logic_step_seq + 1;
                frame.contact_update = decision.target;
                g.animation_pass = State::AnimationPass::Decide;
            } else if (decision.kind == Decision::Launch) {
                capture_setup_pose(task, decision.target);
            }
        } else if (auto it = g.frames.find(task); it != g.frames.end()) {
            const auto& frame = it->second;
            const bool same_action = frame.expected_action == c.r[1];
            repeat_idle = same_action && frame.idle_replay == g.logic_step_seq;
            if (same_action && frame.contact_replay == g.logic_step_seq) {
                g.animation_pass = State::AnimationPass::ContactOnly;
                c.r[1] = frame.contact_update;
            }
        }
    }
    if (!ordered_idle && !repeat_idle && !actor_clock)
        return false;
    auto& frame = g.frames[task];
    if (repeat_idle || (!ordered_idle && !tick_edge())) {
        if (frame.group != group || frame.step + 1 != g.logic_step_seq)
            return true;
        hold_history(m, m.read32(task + 0x88u));
        const auto support = m.read8(task + 0xa6u);
        if (support < 32)
            hold_history(m, 0x8c3fba5cu + support * 48u);
        g.replay = {task, c.r[15], 0, frame.contact, projection(m)};
        c.pr = 0x8c05f3d0u;
        return true;
    }
    const auto pos = m.read32(task + 0x88u);
    frame.pos = (g.combat && frame.step + 2 == g.logic_step_seq && is_ram(pos)) ? pos : 0;
    if (frame.pos) {
        frame.previous_x = static_cast<std::int32_t>(m.read32(pos + 20u));
        frame.previous_y = static_cast<std::int32_t>(m.read32(pos + 24u));
    }
    frame.contact = false;
    frame.step = g.logic_step_seq;
    frame.group = group;
    frame.poses.clear();
    g.actor = task;
    if (g.combat) {
        g.native_actor_step = true;
        g.combat = false;
        g_combat_active.store(false, std::memory_order_relaxed);
    }
    return false;
}

void remember_actor_draw(sh4::Ctx& c, Memory& m) {
    const auto task = g.actor ? g.actor : g.setup_pose;
    if (!task)
        return;
    auto it = g.frames.find(task);
    if (it == g.frames.end())
        return;
    auto& pose = it->second.poses.emplace_back();
    pose.params = projection(m);
    std::copy_n(&c.r[4], 4, pose.regs.begin());
    for (unsigned i = 0; i < pose.stack.size(); ++i) pose.stack[i] = m.read32(c.r[15] + 4u * i);
    pose.cam_x = camera_pixel(m, 0);
    pose.cam_y = camera_pixel(m, 4);
    const auto& frame = it->second;
    if (frame.pos && m.read32(task + 0x88u) == frame.pos) {
        // Draw the midpoint now and the unmodified endpoint next. A warp,
        // a respawn or a scroll wrap must never sweep across the screen.
        const auto midpoint = [](std::int64_t previous, std::int32_t current) {
            const auto delta = previous - current;
            if (delta < -(32 << 16) || delta > (32 << 16))
                return 0;
            return static_cast<int>(((previous + current) >> 17) - (current >> 16));
        };
        c.r[5] += midpoint(frame.previous_x, static_cast<std::int32_t>(m.read32(frame.pos + 20u)));
        c.r[6] -= midpoint(frame.previous_y, static_cast<std::int32_t>(m.read32(frame.pos + 24u)));
    }
}

void remember_actor_contact(std::uint32_t task) {
    if (task && (task == g.actor || task == g.setup_pose)) {
        if (auto it = g.frames.find(task); it != g.frames.end())
            it->second.contact = true;
    }
}

void end_actor_step(sh4::Ctx& c, Memory& m, SpriteSubmit submit, SpriteSubmit contact) {
    if ((g.actor || full_animation_step())) {
        if (auto it = g.frames.find(g.dispatch_task); it != g.frames.end())
            it->second.expected_action = m.read32(g.dispatch_task + 8u);
    }
    g.animation_pass = State::AnimationPass::Normal;
    if (g.setup_pose) {
        auto it = g.frames.find(g.setup_pose);
        if (it != g.frames.end() && m.read32(g.setup_pose + 8u) != it->second.setup_target)
            it->second.setup_target = 0;
        g.setup_pose = 0;
    }
    if (g.combat && is_ram(g.dispatch_task)) {
        const auto it = g.private_clocks.find(g.dispatch_task);
        if (it != g.private_clocks.end() && it->second.born + 1 == g.logic_step_seq) {
            auto& clocks = it->second;
            clocks.short_init = clocks.entry != m.read32(g.dispatch_task + 8u);
            // Move the initializer's draw to the decision pass, not the
            // first integration. Never hold an unrelated replacement action.
            if (g.phase && clocks.setup_only && clocks.short_init)
                clocks.deferred_motion = m.read32(g.dispatch_task + 8u);
        }
    }
    g.dispatch_task = 0;
    g.actor = 0;
    if (g.native_actor_step) {
        g.native_actor_step = false;
        g.combat = true;
        g_combat_active.store(true, std::memory_order_relaxed);
    }
    // A SH-4 interrupt may unwind the host call stack. Always resume through
    // the dispatcher's real return PC, restoring SP and continuing the batch
    // from its next command, even when there was no C++ return.
    auto& r = g.replay;
    if (!r.task || m.read32(kCurTaskPtr) != r.task)
        return;
    c.r[15] = r.sp;
    if (r.contact) {
        r.contact = false;
        c.r[4] = r.task;
        c.pr = 0x8c05f3d0u;
        c.pc = 0x8c05f3ccu;
        contact(c, m);
    }
    auto it = g.frames.find(r.task);
    if (it != g.frames.end()) {
        const auto& poses = it->second.poses;
        while (r.index < poses.size()) {
            const auto& pose = poses[r.index++];
            set_projection(m, pose.params);
            std::copy(pose.regs.begin(), pose.regs.end(), &c.r[4]);
            c.r[5] += pose.cam_x - camera_pixel(m, 0);
            c.r[6] += camera_pixel(m, 4) - pose.cam_y;
            c.r[15] = r.sp - 48u;
            c.pr = 0x8c05f3d0u;
            c.pc = 0x8c05f3ccu;
            for (unsigned i = 0; i < pose.stack.size(); ++i)
                m.write32(c.r[15] + i * 4u, pose.stack[i]);
            submit(c, m);
            c.r[15] = r.sp;
        }
    }
    set_projection(m, r.saved);
    r = {};
}

bool hold_private_clock(std::uint32_t field, std::uint32_t site) {
    // A native 2INT pass (including actor replay's full tick) already
    // contributes a whole tick. Leave any fractional remainder intact.
    if (!g.combat || !is_ram(g.dispatch_task) || field < 0x8c000000u || field >= 0x8d000000u)
        return false;
    const auto key = (static_cast<std::uint64_t>(field) << 32) | site;
    auto& task = g.private_clocks[g.dispatch_task];
    // A separate one-visit initializer normally takes one full 2INT tick.
    // In 1INT its successor can already move and collide on the other half,
    // but a newly started timer must not consume that half as well.
    if (task.short_init && task.born + 2 == g.logic_step_seq && !task.fields.contains(key))
        return true;
    auto& clock = task.fields[key];
    if (clock.step != g.logic_step_seq) {
        clock.step = g.logic_step_seq;
        clock.half = !clock.half;
    }
    return clock.half;
}

// Called before the signed delay branch, only on an eligible held shot.
// The guest clears the lock flag on every visit, including the half-step
// where the delay and burst refill are held. Zero alone is still waiting.
void maintain_vulcan_lock(const sh4::Ctx& c, Memory& m) {
    const auto work = c.r[3];
    if (!enabled() || !is_ram(g.dispatch_task) || !is_ram(work))
        return;
    auto& lock = g.private_clocks[g.dispatch_task].vulcan_lock;
    if (!c.t) {
        // The native underflow path will lock now, also during a 2INT drain.
        lock = {g.logic_step_seq + 1, work};
        return;
    }
    if (!g.combat || c.r[2] != 0 || lock.next_step != g.logic_step_seq || lock.work != work)
        return;
    const auto angle = m.read16(work + 16u);
    m.write16(c.r[15] + 34u, 1u);
    m.write16(work + 22u, angle);
    m.write16(c.r[15] + 38u, angle);
}

bool hold_lifetime_clock(std::uint32_t field, std::uint32_t site) {
    return hold_private_clock(field, site);
}

bool hold_random_duration(std::uint32_t field, std::uint32_t site) {
    return hold_private_clock(field, site);
}

bool hold_sound_timer(std::uint32_t task) {
    // Init already ran at native speed. Each subsequent 60 Hz visit adds
    // half a tick. A 30 Hz render drain adds a full tick without changing
    // the remainder, even if the global phase is reset at the transition.
    if (!g.combat || !is_ram(task))
        return false;
    if (g.sound_half_steps.erase(task))
        return false;
    g.sound_half_steps.insert(task);
    return true;
}

bool hold_item_clock(std::uint32_t owner, ItemClock clock) {
    // The chain window belongs to a player counter. Other clocks follow
    // the task through in-place transformations, until free/reallocation.
    if (!g.combat || !is_ram_u16(owner))
        return false;
    auto& steps = g.item_steps[owner];
    if (steps.step != g.logic_step_seq) {
        steps.visited = 0;
        steps.step = g.logic_step_seq;
    }
    const unsigned bit = 1u << static_cast<unsigned>(clock);
    // A rotating pickup immediately invokes its replacement's update.
    // Both calls must see the same decision. A native drain consumes one
    // full tick without losing a pending half tick.
    if (!(steps.visited & bit)) {
        steps.visited |= bit;
        steps.half ^= bit;
    }
    // Pre-tested waits must cover two complete visits. Post-decrement
    // expiry, gravity and spin run on entry and every other visit.
    const bool deferred = clock == ItemClock::Pickup || clock == ItemClock::Chain ||
                          clock == ItemClock::Transform || clock == ItemClock::Turn;
    return ((steps.half & bit) != 0) == deferred;
}

void reset_item_clock(std::uint32_t owner, ItemClock clock) {
    auto it = g.item_steps.find(owner);
    if (it == g.item_steps.end())
        return;
    const unsigned bit = 1u << static_cast<unsigned>(clock);
    it->second.half &= ~bit;
    it->second.visited &= ~bit;
}

bool skip_task_clock() noexcept {
    return !tick_edge();
}

bool collision_poll_ready(Memory& m, bool ready) {
    if (!g.combat)
        return ready && !skip_task_clock();
    // The collision lists swap every pass. The initial cooldown still
    // expires on a main tick. Once open, register in both lists until the
    // task changes action, resets its cooldown, or is recycled.
    const auto task = m.read32(kCurTaskPtr);
    if (!is_ram(task))
        return ready && tick_edge();
    if (!ready) {
        g.open_polls.erase(task);
        return false;
    }
    const auto owner = m.read32(task + 8u);
    if (tick_edge()) {
        g.open_polls[task] = owner;
        return true;
    }
    const auto it = g.open_polls.find(task);
    return it != g.open_polls.end() && it->second == owner;
}

static bool owns_action(Memory& m, std::uint32_t task, std::uint32_t owner) {
    // The two player slots sample input every pass. A nested call on a
    // child, a helper or a stale callback cannot schedule for its parent.
    return is_ram(task) && task != 0x8C3BCE20u && task != 0x8C3BCED4u &&
           m.read32(kCurTaskPtr) == task && m.read32(task + 8u) == owner;
}

void queue_action(Memory& m, std::uint32_t task, std::uint32_t from, std::uint32_t to) {
    if (!g.combat || g.phase || !owns_action(m, task, from))
        return;
    g.action_entries[task] = {from, to};
}

std::uint32_t action_dispatch(std::uint32_t task, std::uint32_t target) {
    if (g.combat) {
        const auto it = g.private_clocks.find(task);
        if (it != g.private_clocks.end() && it->second.rearm_step == g.logic_step_seq &&
            it->second.rearm_target == target)
            return it->second.rearm_tail;
    }
    if (g.phase && !g.action_entries.empty()) {
        const auto it = g.action_entries.find(task);
        if (it != g.action_entries.end() && it->second.target == target) {
            // The actual task+8 already holds the new action. Never undo a
            // later override (death, cleanup), or delay a direct guest call.
            return it->second.owner;
        }
    }
    return target;
}

bool motion_only(Memory& m, std::uint32_t task, std::uint32_t owner) {
    if (!g.combat || !g.phase || g.action_entries.empty())
        return false;
    const auto it = g.action_entries.find(task);
    return it != g.action_entries.end() && it->second.owner == owner &&
           m.read32(kCurTaskPtr) == task && m.read32(task + 8u) == it->second.target;
}

bool hold_completion(Memory& m, std::uint32_t task, std::uint32_t owner, std::uint32_t site) {
    if (!g.combat || !g.phase || !owns_action(m, task, owner))
        return false;
    const auto anim = m.read32(task + 0x5Cu);
    if (!is_ram(anim))
        return false;
    g.completions[task] = {owner, site, anim, m.read32(anim), m.read16(anim + 12u)};
    return true;
}

bool take_completion(Memory& m, std::uint32_t task, std::uint32_t owner, std::uint32_t site) {
    if (!g.combat || g.phase || g.completions.empty())
        return false;
    const auto it = g.completions.find(task);
    if (it == g.completions.end())
        return false;
    const auto& done = it->second;
    if (done.site != site || done.owner != owner || !owns_action(m, task, owner) ||
        m.read32(task + 0x5Cu) != done.animation || m.read32(done.animation) != done.script ||
        m.read16(done.animation + 12u) != done.action)
        return false;
    // The terminal command rewinds to the last WAIT. Running the VM again
    // would reload that delay, potentially replaying its preceding events.
    g.completions.erase(it);
    return true;
}

void before_motion_vm(Memory& m, std::uint32_t task, std::uint32_t anim) {
    g.motion_pos = 0;
    if (g.motion_waits.empty())
        return;
    auto it = g.motion_waits.find(task);
    if (it == g.motion_waits.end())
        return;
    const auto& last = it->second;
    if (last.step == g.logic_step_seq)
        return;
    if (last.step + 1 != g.logic_step_seq || last.anim != anim || m.read32(task + 0x5cu) != anim ||
        last.action != m.read16(anim + 12u) || last.speed != m.read16(anim + 18u) ||
        last.left != static_cast<std::int16_t>(m.read16(anim + 16u)) ||
        m.read32(anim) != (last.left > 0 ? last.wait : last.next)) {
        g.motion_waits.erase(it);
        return;
    }
    if (last.half == g.combat)
        return;
    // WAIT was charged on the preceding visit. On a 1/2-VBlank transition
    // charge the actual interval once, before running any following commands.
    const int step = static_cast<int>(last.speed);
    const int adjusted = last.left + (g.combat ? step : -step);
    if (adjusted < -32768 || adjusted > 32767)
        return;
    m.write16(anim + 16u, static_cast<std::uint16_t>(adjusted));
    if ((adjusted > 0) != (last.left > 0))
        m.write32(anim, adjusted > 0 ? last.wait : last.next);
}

void after_motion_wait(Memory& m, std::uint32_t sp) {
    if ((!g.combat && g.motion_waits.empty()))
        return;
    const auto task = m.read32(sp + 20u);
    const auto anim = m.read32(sp + 16u);
    if (!is_ram(task) || !is_ram(anim) || m.read32(task + 0x5cu) != anim)
        return;
    const auto wait = m.read32(anim);
    const auto next = m.read32(sp + 12u);
    // Bytecode is unaligned. Keep short waits and terminal notifications
    // on the original path. Only a confirmed relative move can arm a run.
    if (wait < 0x8c000000u || wait > 0x8cfffff5u || next != wait + 10u || m.read8(wait) != 1u ||
        m.read8(wait + 1u) < 3u || m.read8(next) == 4u)
        return;
    const auto action = m.read16(anim + 12u);
    const auto speed = m.read16(anim + 18u);
    if (!speed || speed > 256u)
        return;
    const auto it = g.motion_waits.find(task);
    const bool continuing = it != g.motion_waits.end() && it->second.step + 1 == g.logic_step_seq &&
                            it->second.anim == anim && it->second.action == action;
    if (!continuing && (!g.motion_pos || g.motion_pos != m.read32(task + 0x88u)))
        return;
    g.motion_waits[task] = {g.logic_step_seq,
                            anim,
                            wait,
                            next,
                            action,
                            speed,
                            static_cast<std::int16_t>(m.read16(anim + 16u)),
                            g.combat};
}

void mark_script_distance(std::uint32_t pos, unsigned axis, std::uint32_t distance) noexcept {
    g.motion_pos = pos;
    mark_distance(pos, axis, distance);
}

bool periodic_event_allow(std::uint32_t, bool cond_hit, Memory&) {
    return cond_hit && tick_edge();
}

bool periodic_helper_allow(std::uint32_t, Memory&) {
    return tick_edge();
}

std::uint32_t preview_motion(std::uint32_t pos, unsigned axis, std::uint32_t velocity) noexcept {
    if (!g.combat || !velocity)
        return velocity;
    const auto it = g.carry.find((static_cast<std::uint64_t>(pos) << 2) | axis);
    const std::int64_t previous = it == g.carry.end() ? 0 : it->second;
    return static_cast<std::uint32_t>((static_cast<std::int32_t>(velocity) + previous) / 2);
}

std::uint32_t compound_velocity(Memory& m, std::uint32_t pos, unsigned axis, std::uint32_t velocity,
                                bool commit) {
    if ((!g.combat && g.sweeps.empty()) || !is_ram(pos))
        return velocity;
    const auto task = m.read32(kCurTaskPtr);
    const bool owned = is_ram(task) && m.read32(task + 0x88u) == pos;
    const auto cb = owned ? m.read32(task + 8u) : 0u;
    // Commit only after both axis loads, so all probes observe the previous step.
    const auto remember_half_step = [&] {
        g.sweeps[task] = {
            g.logic_step_seq,
            cb,
            pos,
            {static_cast<std::int32_t>(m.read32(pos + 8u)), static_cast<std::int32_t>(velocity)}};
    };
    if (!g.combat) {
        // One full update with half a step still outstanding advances by
        // half the previous velocity plus half the current one.
        const auto* pending = owned ? g.pending_sweep(task, cb, pos) : nullptr;
        if (!pending)
            return velocity;
        const auto total = static_cast<std::int64_t>(pending->velocity[axis]) +
                           static_cast<std::int32_t>(velocity);
        if (commit && axis == 1)
            remember_half_step();
        return static_cast<std::uint32_t>(total / 2);
    }
    if (!commit)
        return preview_motion(pos, axis, velocity);
    if (axis == 0) {
        g.last_move_pass[pos] = g.motion_pass();
        if (owned)
            g.last_move_pass[task] = g.motion_pass();
    } else if (owned) {
        const auto it = g.phys_cadence.find((static_cast<std::uint64_t>(task) << 4) | 3u);
        if (it != g.phys_cadence.end() && it->second.last_pass == g.motion_pass() &&
            it->second.cb == cb && it->second.substep == 0u)
            remember_half_step();
        else
            g.sweeps.erase(task);
    }
    return static_cast<std::uint32_t>(
        g.half_step(pos, static_cast<std::uint8_t>(axis), static_cast<std::int32_t>(velocity)));
}

void mark_distance(std::uint32_t pos, unsigned axis, std::uint32_t distance) noexcept {
    if (g.combat && axis < g.distances.size() && is_ram(pos))
        g.distances[axis] = {pos, distance};
}

SavedD21c move_d21c_pre(sh4::Ctx& c, Memory& m) {
    SavedD21c s{};
    if (!g.combat)
        return s;
    const std::uint32_t pos = c.r[4];
    if (!is_ram(pos))
        return s;
    s.pos = pos;
    s.orig_vx = static_cast<std::int32_t>(m.read32(pos + 8u));
    s.orig_vy = static_cast<std::int32_t>(m.read32(pos + 12u));
    s.active = true;
    g.last_move_pass[pos] = g.motion_pass();
    const std::uint32_t cur_task = m.read32(kCurTaskPtr);
    if (is_ram(cur_task) && m.read32(cur_task + 0x88u) == pos)
        g.last_move_pass[cur_task] = g.motion_pass();
    const std::int32_t hvx = g.position_delta(pos, 0u, s.orig_vx);
    const std::int32_t hvy = g.position_delta(pos, 1u, s.orig_vy);
    m.write32(pos + 8u, static_cast<std::uint32_t>(hvx));
    m.write32(pos + 12u, static_cast<std::uint32_t>(hvy));
    return s;
}

void move_d21c_post(sh4::Ctx&, Memory& m, const SavedD21c& saved) {
    if (!saved.active)
        return;
    m.write32(saved.pos + 8u, static_cast<std::uint32_t>(saved.orig_vx));
    m.write32(saved.pos + 12u, static_cast<std::uint32_t>(saved.orig_vy));
}

void mark_sweep_distance(std::uint32_t task, SweepKind kind) noexcept {
    if (g.combat && task == g.dispatch_task)
        g.sweep_kind = kind;
}

std::uint32_t walk_distance(std::uint32_t pos, std::uint32_t velocity) noexcept {
    if (!g.combat || !velocity)
        return velocity;
    // Budgets are debited after the sweep, when the carry already belongs to
    // the next visit. Reuse the exact step unless contact changed the speed.
    if (pos && pos == g.walk_pos && velocity == static_cast<std::uint32_t>(g.walk_vx))
        return static_cast<std::uint32_t>(g.walk_dx);
    return static_cast<std::uint32_t>(static_cast<std::int32_t>(velocity) / 2);
}

namespace {

// 0x8c0b2cca saves the caller's PR and task in its guest frame. Its third
// caller (0x8c0763a2) has already integrated both axes in the ground solver.
bool split_object_sweep(Memory& m, std::uint32_t sp) {
    if (!g.combat || !is_ram(sp))
        return false;
    const auto pr = m.read32(sp + 52u);
    return pr == 0x8c073caau || pr == 0x8c074066u;
}

Saved72510 prepare_sweep(Memory& m, std::uint32_t task, std::uint32_t vx, std::uint32_t vy) {
    Saved72510 s{};
    s.task = task;
    // Consume only the next sweep of this task. A probe is already a
    // complete segment. A VM horizontal step can still have gravity on Y.
    if (s.task == g.dispatch_task && g.sweep_kind != SweepKind::Velocity) {
        const auto kind = g.sweep_kind;
        g.sweep_kind = SweepKind::Velocity;
        if (kind == SweepKind::Probe)
            return s;
        s.fixed_x = true;
    }
    s.orig_vx = static_cast<std::int32_t>(vx);
    s.orig_vy = static_cast<std::int32_t>(vy);
    s.half_vx = s.fixed_x ? s.orig_vx : g.half_step(s.task, 0u, s.orig_vx);
    if (is_ram(s.task)) {
        g.last_move_pass[s.task] = g.motion_pass();
        const std::uint32_t pos = m.read32(s.task + 0x88u);
        if (s.task == g.dispatch_task) {
            g.walk_pos = pos;
            g.walk_vx = s.orig_vx;
            g.walk_dx = s.half_vx;
        }
        if (is_ram(pos))
            g.last_move_pass[pos] = g.motion_pass();
    }
    s.half_vy = g.half_step(s.task, 1u, s.orig_vy);
    s.active = true;
    return s;
}

}  // namespace

void preview_object_sweep(Memory& m, std::uint32_t sp) {
    if (!split_object_sweep(m, sp))
        return;
    const auto task = m.read32(sp + 48u);
    const auto kind = task == g.dispatch_task ? g.sweep_kind : SweepKind::Velocity;
    // Change only the local prediction. Leave the full speed in scratch for
    // the no-contact and rebound paths, and don't consume any remainder yet.
    if (kind == SweepKind::Velocity)
        m.write32(sp + 36u, preview_motion(task, 0, m.read32(sp + 36u)));
    if (kind != SweepKind::Probe)
        m.write32(sp + 32u, preview_motion(task, 1, m.read32(sp + 32u)));
}

void finish_object_sweep(Memory& m, std::uint32_t sp) {
    if (!split_object_sweep(m, sp))
        return;
    const auto vx = m.read32(kScratchVx);
    const auto vy = m.read32(kScratchVy);
    if (!(m.read8(sp + 21u) & 0x80u)) {
        // The normal terrain sweep will consume the step, possibly after
        // a bounce (0x20/0x40) has replaced the incoming velocity.
        m.write32(sp + 36u, vx);
        m.write32(sp + 32u, vy);
        return;
    }
    // Advance the motion clock once using the incoming speed. The guest has
    // already resolved both displacement components against all the boxes.
    prepare_sweep(m, m.read32(sp + 48u), vx, vy);
}

Saved72510 move_72510_pre(sh4::Ctx& c, Memory& m) {
    if (!g.combat)
        return {};
    // 07558e has already integrated the velocity. Its eight calls pass
    // geometry, probe offsets or the final displacement, never raw speed.
    switch (c.pr) {
        case 0x8c075728u:
        case 0x8c075822u:
        case 0x8c075a92u:
        case 0x8c075cbau:
        case 0x8c075dd2u:
        case 0x8c076032u:
        case 0x8c076406u:
        case 0x8c076458u:
            return {};
    }
    // The sweep helper also serves absolute placement and geometric queries.
    // Exclude those before touching velocity carry or acceleration cadence.
    switch (c.pr) {
        // Dynamic contacts are already resolved at half-step precision.
        // Both callers reload the task's own velocity after the sweep.
        case 0x8c073cd6u:
        case 0x8c0740a0u:
        case 0x8c073a6au:  // zero-distance ground contact
        case 0x8c07472cu:  // fixed-length segments
        case 0x8c0747f4u:  // probe flags
        case 0x8c07489cu:  // segment between two points
        case 0x8c0749e4u:  // placement offset
        case 0x8c074aa0u:  // parent-relative placement
            return {};
    }
    const std::uint32_t sp = c.r[15];
    if (!is_ram(sp))
        return {};
    const auto s = prepare_sweep(m, c.r[4], m.read32(sp), m.read32(sp + 4u));
    if (!s.active)
        return s;
    m.write32(sp + 0u, static_cast<std::uint32_t>(s.half_vx));
    m.write32(sp + 4u, static_cast<std::uint32_t>(s.half_vy));
    return s;
}

void move_72510_post(sh4::Ctx&, Memory& m, const Saved72510& saved) {
    if (!saved.active)
        return;
    const auto out_vx = static_cast<std::int32_t>(m.read32(kScratchVx));
    const auto out_vy = static_cast<std::int32_t>(m.read32(kScratchVy));

    if (!saved.fixed_x) {
        if (out_vx == saved.half_vx) {
            m.write32(kScratchVx, static_cast<std::uint32_t>(saved.orig_vx));
        } else if (out_vx != 0) {
            m.write32(kScratchVx,
                      static_cast<std::uint32_t>(clamp_s32(static_cast<std::int64_t>(out_vx) * 2)));
        }
    }

    if (out_vy == saved.half_vy) {
        m.write32(kScratchVy, static_cast<std::uint32_t>(saved.orig_vy));
    } else if (out_vy != 0) {
        m.write32(kScratchVy,
                  static_cast<std::uint32_t>(clamp_s32(static_cast<std::int64_t>(out_vy) * 2)));
    }
}

bool player_air_skip_gravity(std::uint32_t pos_addr) {
    if (!g.combat)
        return false;
    auto& st = g.air_grav[pos_addr];
    if (st.last_vb == 0 || g.vblank > st.last_vb + 1u) {
        // First VBlank of a jump/fall: apply gravity immediately so initial arc matches Group A.
        st.last_vb = g.vblank;
        st.parity = 0u;
        return false;
    }
    if (g.vblank == st.last_vb) {
        // Second call within the same VBlank (should not happen): skip duplicate gravity.
        return true;
    }
    st.last_vb = g.vblank;
    st.parity ^= 1u;
    return st.parity == 1u;
}

// An upper-body cancel request is provisional until the animation VM has
// run. In the original two-tick pass a terminal WAIT overrides the request.
// Do not let a re-entry run between its two halves. The VM still owns END,
// including any ordinary input, drawing and completion work on the last tick.
bool final_cancel_window(Memory& m, std::uint32_t player_data) {
    if (!g.combat || !is_ram(player_data))
        return false;
    int left = static_cast<std::int16_t>(m.read16(player_data + 0x2cu));
    const auto rate = static_cast<std::int16_t>(m.read16(player_data + 0x2eu));
    if (rate <= 0)
        return false;
    const auto wait = m.read32(player_data + 0x1cu);
    if (wait < 0x8c000000u || wait > 0x8cfffff5u || m.read8(wait) != 1u ||
        m.read8(wait + 10u) != 4u)
        return false;
    // The reservation may precede loading a fresh WAIT in this very
    // callback. Peek at that duration without advancing the animation VM.
    if (!g.phase && left == 0 && m.read8(wait + 8u) == 0u)
        left = static_cast<int>(m.read8(wait + 9u)) << 8;
    return left > rate && left <= 2 * rate;
}

bool player_fire_cancel_hold(std::uint32_t player_data_addr, bool can_cancel,
                             std::uint32_t delay_vbs) {
    if (!g.combat || !can_cancel) {
        g.fire_cancel_vb.erase(player_data_addr);
        return false;
    }
    auto [it, inserted] = g.fire_cancel_vb.emplace(player_data_addr, g.vblank);
    if (inserted)
        return delay_vbs > 0u;
    return (g.vblank - it->second) < delay_vbs;
}

float background_scroll_dx(Memory& m, float dx) {
    // In 4-02 and 4-03 the script advances the layers independently of the
    // camera. A render drain still consumes a full 2INT step.
    if (!combat_active())
        return dx;
    const auto scene = m.read16(kSceneId);
    if (scene != 15u && scene != 16u)
        return dx;
    // The camera autoscroll and follow paths already split their movement.
    if (m.read16(kCameraAutoSpeed) != 0 || (m.read8(kScrollMode) & 1u))
        return dx;
    return dx * 0.5f;
}

bool cam_x_pre(sh4::Ctx& c, Memory&) {
    if (!g.combat || g.phase == 0u || !g.cam_dx_valid)
        return false;
    c.r[0] = static_cast<std::uint32_t>(g.half_step(kCamXKey, 0u, g.cam_dx_30hz));
    return true;
}

void cam_x_post(sh4::Ctx& c, Memory&) {
    if (!g.combat)
        return;
    g.cam_dx_30hz = static_cast<std::int32_t>(c.r[0]);
    g.cam_dx_valid = true;
    c.r[0] = static_cast<std::uint32_t>(g.half_step(kCamXKey, 0u, g.cam_dx_30hz));
}

bool cam_y_pre(sh4::Ctx& c, Memory&) {
    if (!g.combat || g.phase == 0u || !g.cam_dy_valid)
        return false;
    c.r[0] = static_cast<std::uint32_t>(g.half_step(kCamYKey, 1u, g.cam_dy_30hz));
    return true;
}

void cam_y_post(sh4::Ctx& c, Memory&) {
    if (!g.combat)
        return;
    g.cam_dy_30hz = static_cast<std::int32_t>(c.r[0]);
    g.cam_dy_valid = true;
    c.r[0] = static_cast<std::uint32_t>(g.half_step(kCamYKey, 1u, g.cam_dy_30hz));
}

std::uint32_t cam_autoscroll_half(std::uint32_t raw_delta) {
    if (!g.combat)
        return raw_delta;
    return static_cast<std::uint32_t>(
        g.half_step(kCamAutoKey, 0u, static_cast<std::int32_t>(raw_delta)));
}

void spawn_vel_post(Memory& m, std::uint32_t dst_task) {
    if (!g.combat || !is_ram(dst_task))
        return;
    const std::uint32_t pos = m.read32(dst_task + 0x88u);
    if (!is_ram(pos))
        return;
    const auto vx = static_cast<std::int32_t>(m.read32(pos + 8u));
    const auto vy = static_cast<std::int32_t>(m.read32(pos + 12u));
    m.write32(pos + 8u, static_cast<std::uint32_t>(clamp_s32(static_cast<std::int64_t>(vx) * 2)));
    m.write32(pos + 12u, static_cast<std::uint32_t>(clamp_s32(static_cast<std::int64_t>(vy) * 2)));
}

namespace {

class Experimental60Fps final : public boot::NonTexturePatch {
public:
    Experimental60Fps()
        : NonTexturePatch({"experimental_60fps", "patch.experimental_60fps",
                           "Experimental 60 Hz combat updates for offline play. Restart to apply.",
                           MenuOption::toggle(false), false}) {}

    ~Experimental60Fps() override {
        if (owner_ == this)
            reset();
    }

    bool configure(int value, const boot::PatchOptions& options) override {
        reset();
        if (!value || !options.atomiswave || options.game_id != "mslug6")
            return false;
        owner_ = this;
        textures.protect = true;
        g_enabled.store(true, std::memory_order_relaxed);
        return true;
    }

    void on_machine_ready(System& sys, aw::Machine*) override {
        if (owner_ == this)
            textures.memory = &sys.memory;
    }

    void on_pvr_ready(pvr::Core& core) override {
        if (owner_ != this)
            return;
        textures.core = &core;
        core.on_list_change = [](std::uint32_t isp, pvr::Core::ListChange change) {
            textures.list_change(isp, change);
        };
        core.texture_handoff = [](std::uint32_t isp, bool saved, bool screen) {
            return textures.submitted(isp, saved, screen);
        };
    }

    void on_guest_vblank(System&) override {
        if (owner_ == this)
            ++g.vblank;
    }

private:
    // A registry used just to build the settings menu must not reset a running game.
    inline static Experimental60Fps* owner_ = nullptr;
    static void reset() {
        g_enabled.store(false, std::memory_order_relaxed);
        g.reset_all();
        textures = {};
        owner_ = nullptr;
    }
};
}  // namespace
}  // namespace dream::mslug6::p2

namespace dream::mslug6::patches {
std::unique_ptr<boot::Patch> make_experimental_60fps_patch() {
    return std::make_unique<p2::Experimental60Fps>();
}
}  // namespace dream::mslug6::patches
