#pragma once

#include <cstdint>

namespace dream::sh4 {
struct Ctx;
}

namespace dream {
class Memory;
class Checkpoint;
}  // namespace dream

namespace dream::mslug6::p2 {

bool enabled() noexcept;
bool combat_active() noexcept;
void capture_pending_textures(Checkpoint&);

struct SavedD21c {
    std::uint32_t pos = 0;
    std::int32_t orig_vx = 0;
    std::int32_t orig_vy = 0;
    bool active = false;
};

// The terrain routine also accepts an instantaneous probe or a VM displacement.
enum class SweepKind { Velocity, Probe, ScriptX };
void mark_sweep_distance(std::uint32_t task, SweepKind kind) noexcept;
void preview_object_sweep(Memory& m, std::uint32_t sp);
void finish_object_sweep(Memory& m, std::uint32_t sp);

std::uint32_t walk_distance(std::uint32_t pos, std::uint32_t velocity) noexcept;

struct Saved72510 {
    std::uint32_t task = 0;
    std::int32_t orig_vx = 0;
    std::int32_t orig_vy = 0;
    std::int32_t half_vx = 0;
    std::int32_t half_vy = 0;
    bool fixed_x = false;
    bool active = false;
};

// Called inside fn_8c05b364 right after wait_target is chosen.
void on_wait_target(sh4::Ctx& c, Memory& m);
void begin_texture_prepare(Memory& m);

// S3L: the actor clock covers the entire task callback, including child poses.
using SpriteSubmit = void (*)(sh4::Ctx&, Memory&);
struct Decision {
    enum Kind { Normal, Idle, Contact, Launch } kind = Normal;
    std::uint32_t target = 0;
};
bool begin_actor_step(sh4::Ctx& c, Memory& m, Decision decision);
bool hold_ordered_transition() noexcept;
bool repeat_contact_only() noexcept;
bool full_animation_step() noexcept;
bool skip_probability_poll() noexcept;
bool reuse_animation_sample(sh4::Ctx& c, std::uint32_t task, std::uint32_t field,
                            std::uint32_t site);
void remember_animation_sample(const sh4::Ctx& c, std::uint32_t task, std::uint32_t field,
                               std::uint32_t site);
void capture_setup_pose(std::uint32_t task, std::uint32_t target);
bool commit_setup_contact(std::uint32_t site, bool hit);
bool hold_random_duration(std::uint32_t field, std::uint32_t site);
void mark_projectile(Memory& m, std::uint32_t task, std::uint32_t entry, bool setup);
void note_release_handoff(std::uint32_t task, std::uint32_t target);
void note_rearm(std::uint32_t task, std::uint32_t target, std::uint32_t tail);
bool queue_slot_return(Memory& m, std::uint32_t player, std::uint32_t data);
bool landing_event(Memory& m, std::uint32_t owner, std::uint32_t site, bool hit);
bool hold_velocity_feedback(std::uint32_t task);
bool hold_fade_step() noexcept;
void remember_actor_draw(sh4::Ctx& c, Memory& m);
void remember_actor_contact(std::uint32_t task);
void end_actor_step(sh4::Ctx& c, Memory& m, SpriteSubmit submit, SpriteSubmit contact);

// Draining a queued render may leave a half-integrated sweep outstanding.
bool track_task_steps() noexcept;
void before_motion_vm(Memory& m, std::uint32_t task, std::uint32_t anim);
void after_motion_wait(Memory& m, std::uint32_t sp);

// Called inside fn_8c05b748 right after 0x8C386946 and *(r2 + 8) are incremented.
void on_logic_step_after_tick(sh4::Ctx& c, Memory& m);

// Called inside fn_8c05ba04 right after 0x8C386946 and *(r2 + 8) are reset to 0.
void on_logic_tick_reset() noexcept;

// Unified 1INT logic clock predicate: true strictly once per 30 Hz logical step (phase == 0),
// false on the secondary 60 Hz substep (phase == 1); always true outside 60 Hz combat.
bool tick_edge() noexcept;

// Equivalent inverse for concise branch gates (!tick_edge()).
bool skip_30hz_event() noexcept;

// Stage 3F. A secondary pass still runs motion, collision and rendering.
bool skip_task_clock() noexcept;
bool hold_private_clock(std::uint32_t field, std::uint32_t site);
void maintain_vulcan_lock(const sh4::Ctx& c, Memory& m);
bool hold_lifetime_clock(std::uint32_t field, std::uint32_t site);
bool final_cancel_window(Memory& m, std::uint32_t player_data);
bool hold_sound_timer(std::uint32_t task);
enum class ItemClock : std::uint8_t {
    Pickup,
    Life,
    Chain,
    Transform,
    State,
    Turn,
    Contact,
    Rotation,
    Gravity,
    Spin
};
bool hold_item_clock(std::uint32_t owner, ItemClock clock);
void reset_item_clock(std::uint32_t owner, ItemClock clock);
bool collision_poll_ready(Memory& m, bool ready);
void mark_script_distance(std::uint32_t pos, unsigned axis, std::uint32_t distance) noexcept;

// Stage 3G. Only the dispatcher delays discrete entries. Direct calls keep
// their original semantics, including the first update from an initializer.
void queue_action(Memory& m, std::uint32_t task, std::uint32_t from, std::uint32_t to);
std::uint32_t action_dispatch(std::uint32_t task, std::uint32_t target);
bool motion_only(Memory& m, std::uint32_t task, std::uint32_t owner);
bool hold_completion(Memory& m, std::uint32_t task, std::uint32_t owner, std::uint32_t site);
bool take_completion(Memory& m, std::uint32_t task, std::uint32_t owner, std::uint32_t site);

// Stage 2 periodic event gate for (0x8C386946 & mask) == 0 consumers.
bool periodic_event_allow(std::uint32_t site_pc, bool cond_hit, Memory& m);

// Stage 2 whole-helper gate (e.g. fn_8c152396, which mutates angle on &3==0 and draws RNG
// otherwise).
bool periodic_helper_allow(std::uint32_t fn_pc, Memory& m);

void on_task_create_post(sh4::Ctx& c, Memory& m);
void on_task_destroy_pre(sh4::Ctx& c, Memory& m);

// Stage 3A: public constant-gravity entry fn_8c073ab0 (0x8c073ac2, 133 callers).
bool phys_73ab0_allow(Memory& m, std::uint32_t task, std::uint32_t pos, std::uint32_t new_vy);

// Stage 3B: public mode-8 (task+0xAA == 8) gravity + >>5 approach in fn_8c0741b0 (L_8c0741f0).
bool phys_741b0_mode8_skip(Memory& m, std::uint32_t task);

// Stage 3C/3D: same-root inline velocity acceleration across MS6 (shad right-shifts,
// self-referencing shar, constant gravity/accel, workspace-stored gravity, plus 13bd68/152b48/c78).
bool phys_inline_accel_allow(Memory& m, std::uint32_t site_pc, std::uint8_t kind,
                             std::uint32_t vel_off, std::uint32_t pos_addr, std::uint32_t new_val);
bool phys_post_lifetime_allow(Memory& m, std::uint32_t site_pc, std::uint32_t task);
void phys_force_post_substep1(Memory& m, std::uint32_t task);
bool phys_post_step_allow(Memory& m, std::uint32_t task);
std::uint32_t spin_half_step(std::uint32_t task, std::uint32_t raw_spin);

// Displacement integrators: signed Q16.16 half-step with per-object 1-bit remainder carry.
// Target checks predict the same step without consuming the carry. A final
// distance or a one-shot placement is already in position units.
std::uint32_t preview_motion(std::uint32_t pos, unsigned axis, std::uint32_t velocity) noexcept;
std::uint32_t compound_velocity(Memory& m, std::uint32_t pos, unsigned axis, std::uint32_t velocity,
                                bool commit);
void mark_distance(std::uint32_t pos, unsigned axis, std::uint32_t distance) noexcept;
SavedD21c move_d21c_pre(sh4::Ctx& c, Memory& m);
void move_d21c_post(sh4::Ctx& c, Memory& m, const SavedD21c& saved);

Saved72510 move_72510_pre(sh4::Ctx& c, Memory& m);
void move_72510_post(sh4::Ctx& c, Memory& m, const Saved72510& saved);

// Player air gravity parity (per-pos, resets on landing) & air horizontal steering shift.
bool player_air_skip_gravity(std::uint32_t pos_addr);

// Preserve original weapon rapid-fire cadence without penalizing first-shot/slow-tap latency.
bool player_fire_cancel_hold(std::uint32_t player_data_addr, bool can_cancel,
                             std::uint32_t delay_vbs);

// Camera scroll X/Y smoothing & auto-scroll half-stepping.
bool cam_x_pre(sh4::Ctx& c, Memory& m);
void cam_x_post(sh4::Ctx& c, Memory& m);
bool cam_y_pre(sh4::Ctx& c, Memory& m);
void cam_y_post(sh4::Ctx& c, Memory& m);
std::uint32_t cam_autoscroll_half(std::uint32_t raw_delta);
float background_scroll_dx(Memory& m, float dx);

// Derived spawn velocity compensation (fn_8c061b90 uses curr - prev, which is 0.5x in 60 Hz).
void spawn_vel_post(Memory& m, std::uint32_t dst_task);

}  // namespace dream::mslug6::p2
