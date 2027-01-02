#include <array>
#include <string>
#include <string_view>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/abi.h"
#include "dream/runtime/system.h"

#include "doctest.h"
#include "game/hooks/p2_60fps.h"
#include "game/patches/registry.h"

namespace dream::mslug6::patches {

TEST_CASE("experimental 60 FPS: visible, opt-in and fixed for the current boot") {
    constexpr std::array factories{make_experimental_60fps_patch};
    boot::Patches patches(factories);
    const auto entries = patches.menu_entries();
    REQUIRE(entries.size() == 1);
    const auto& entry = entries.front();
    CHECK(std::string_view(entry.key) == "experimental_60fps");
    CHECK(std::string_view(entry.label) == "patch.experimental_60fps");
    CHECK(entry.page == PatchPage::Patches);
    CHECK(entry.persistent());
    CHECK_FALSE(entry.live);
    CHECK(entry.configured_value({}) == 0);
    CHECK(entry.configured_value({{"native_60fps_p2", true}}) == 0);
    std::string error;
    auto sys = std::make_unique<System>();
    constexpr boot::PatchOptions game{"mslug6", true, false};
    REQUIRE(patches.configure(PatchSettings{}, game, error));
    CHECK_FALSE(p2::enabled());
    patches.request_live_change(entry.key, true);
    patches.on_guest_vblank(*sys);
    CHECK_FALSE(p2::enabled());
    const PatchSettings chosen{{entry.key, true}};
    REQUIRE(patches.configure(chosen, game, error));
    REQUIRE(p2::enabled());
    {
        boot::Patches menu(factories);
        CHECK(menu.menu_entries().size() == 1);
    }
    CHECK(p2::enabled());
    patches.request_live_change(entry.key, false);
    patches.on_guest_vblank(*sys);
    CHECK(p2::enabled());
    REQUIRE(patches.configure(PatchSettings{{entry.key, false}}, game, error));
    CHECK_FALSE(p2::enabled());
    CHECK_FALSE(p2::combat_active());
    CHECK_FALSE(p2::track_task_steps());
    BareMemory m;
    m.write16(0x8c3fb922u, 15);
    CHECK(p2::background_scroll_dx(m, 0.84375f) == 0.84375f);
    REQUIRE(patches.configure(chosen, {"other", true, false}, error));
    CHECK_FALSE(p2::enabled());
}

TEST_CASE(
    "experimental 60 FPS: carry only an unfinished step across a scene and start attachments with "
    "their parent") {
    auto patch = make_experimental_60fps_patch();
    REQUIRE(patch->configure(1, {"mslug6", true, false}));
    auto sys = std::make_unique<System>();
    BareMemory m;
    sh4::Ctx c{};
    c.r[15] = 0x8ce93000u;
    c.r[2] = 0x8c3d38f0u;
    m.write8(0x8c3fb93du, 4);
    m.write8(0x8c3fb93bu, 0xff);
    m.write8(0x8c38692cu, 2);
    auto wait = [&] {
        patch->on_guest_vblank(*sys);
        m.write8(c.r[15] + 19u, 2);
        p2::on_wait_target(c, m);
        return m.read8(c.r[15] + 19u);
    };
    auto step = [&] {
        for (auto addr : {0x8c386946u, c.r[2] + 8u}) m.write16(addr, m.read16(addr) + 1);
        p2::on_logic_step_after_tick(c, m);
        CHECK(m.read16(0x8c386946u) == m.read16(c.r[2] + 8u));
        return p2::tick_edge();
    };
    REQUIRE(wait() == 1);
    REQUIRE_FALSE(step());
    SUBCASE("VULCAN FIX holds aim only on the half-step after a confirmed lock") {
        sh4::Ctx gun{};
        gun.r[4] = 0x8c3bd0f0u;
        gun.r[3] = 0x8c3d5000u;
        gun.r[15] = 0x8ce92000u;
        m.write16(gun.r[4] + 4u, 0x30u);
        auto advance = [&] {
            REQUIRE(wait() == 1);
            step();
        };
        auto visit = [&](bool waiting, bool expect_lock) {
            const auto work = gun.r[3], sp = gun.r[15];
            REQUIRE_FALSE(p2::begin_actor_step(gun, m, {}));
            m.write8(work + 9u, 3);
            m.write8(work + 10u, 5);
            m.write16(work + 16u, 0xf234u);
            m.write16(work + 22u, 123);
            m.write16(sp + 34u, 0);
            m.write16(sp + 38u, 456);
            gun.r[2] = waiting ? 0u : ~0u;
            gun.t = waiting;
            p2::maintain_vulcan_lock(gun, m);
            CHECK(gun.t == waiting);
            CHECK(m.read16(sp + 34u) == unsigned(expect_lock));
            CHECK(m.read16(work + 22u) == (expect_lock ? 0xf234u : 123u));
            CHECK(m.read16(sp + 38u) == (expect_lock ? 0xf234u : 456u));
            CHECK(m.read8(work + 9u) == 3);
            CHECK(m.read8(work + 10u) == 5);
            p2::end_actor_step(gun, m, nullptr, nullptr);
        };
        visit(true, false);  // Reaching zero does not yet lock the turret.
        advance();
        visit(false, false);  // Native code takes the underflow branch.
        advance();
        visit(true, true);
        advance();
        visit(false, false);
        advance();
        advance();  // A released shot missed the next visit.
        visit(true, false);
        advance();
        visit(false, false);
        advance();
        gun.r[3] += 0x100u;
        visit(true, false);
        advance();
        visit(false, false);
        Checkpoint slot;
        p2::capture_pending_textures(slot);
        slot.restore();
        advance();
        visit(true, false);
    }
    SUBCASE("one-shot terrain sweeps preserve reach without changing ordinary velocity") {
        sh4::Ctx move{};
        constexpr auto task = 0x8c3bd0f0u, sp = 0x8ce92000u;
        constexpr auto out_x = 0x8c3fb99cu, out_y = 0x8c3fb9a0u;
        move.r[4] = task;
        move.r[15] = sp;
        move.pr = 0x8c073e86u;
        m.write16(task + 4u, 0x30u);
        REQUIRE_FALSE(p2::begin_actor_step(move, m, {}));
        auto sweep = [&] {
            m.write32(sp, 0u - (3u << 16));
            m.write32(sp + 4u, 8u << 16);
            return p2::move_72510_pre(move, m);
        };
        p2::mark_sweep_distance(task, p2::SweepKind::Probe);
        CHECK_FALSE(sweep().active);
        CHECK(m.read32(sp) == 0u - (3u << 16));
        CHECK(m.read32(sp + 4u) == (8u << 16));

        p2::mark_sweep_distance(task + 0xb4u, p2::SweepKind::Probe);
        const auto ordinary = sweep();
        REQUIRE(ordinary.active);
        CHECK(ordinary.half_vx == -98304);
        CHECK(ordinary.half_vy == 262144);

        p2::mark_sweep_distance(task, p2::SweepKind::ScriptX);
        const auto scripted = sweep();
        REQUIRE(scripted.active);
        CHECK(scripted.half_vx == -196608);
        CHECK(scripted.half_vy == 262144);
        m.write32(out_x, 0u - (1u << 16));  // Clipped by a wall.
        m.write32(out_y, 4u << 16);
        p2::move_72510_post(move, m, scripted);
        CHECK(m.read32(out_x) == 0u - (1u << 16));
        CHECK(m.read32(out_y) == (8u << 16));
        CHECK(sweep().half_vx == -98304);

        constexpr auto pos = task + 0x60u;
        m.write32(task + 0x88u, pos);
        for (auto dx : {1, 2}) {
            m.write32(sp, 3u);  // Odd Q16 velocity alternates two unequal steps.
            const auto walked = p2::move_72510_pre(move, m);
            CHECK(walked.half_vx == dx);
            CHECK(p2::walk_distance(pos, 3u) == static_cast<std::uint32_t>(dx));
            CHECK(p2::walk_distance(pos, 0u) == 0u);
            CHECK(p2::walk_distance(pos + 4u, 3u) == 1u);
        }
        p2::end_actor_step(move, m, nullptr, nullptr);
    }
    SUBCASE("moving boxes resolve a single half step before the terrain sweep") {
        constexpr auto task = 0x8c3bd0f0u, sp = 0x8ce92000u;
        constexpr auto vx = 0x8c3fb99cu, vy = 0x8c3fb9a0u;
        constexpr auto x = sp + 36u, y = sp + 32u;
        sh4::Ctx move{};
        move.r[4] = task;
        move.r[15] = sp + 56u;
        m.write32(sp + 48u, task);
        auto predict = [&](unsigned caller, unsigned dx, unsigned dy) {
            m.write32(sp + 52u, caller);
            m.write32(vx, dx);
            m.write32(vy, dy);
            m.write32(x, dx);
            m.write32(y, dy);
            p2::preview_object_sweep(m, sp);
            CHECK(m.read32(vx) == dx);
            CHECK(m.read32(vy) == dy);
        };
        auto finish = [&](unsigned flags, unsigned caller) {
            m.write8(sp + 21u, static_cast<std::uint8_t>(flags));
            p2::finish_object_sweep(m, sp);
            move.pr = caller;
            m.write32(move.r[15], m.read32(x));
            m.write32(move.r[15] + 4u, m.read32(y));
            return p2::move_72510_pre(move, m);
        };
        SUBCASE("a closing wall pushes past the whole gap including the last fixed-point bit") {
            predict(0x8c073caau, 258668u, 64615u);
            CHECK(m.read32(x) == 129334u);
            CHECK(m.read32(y) == 32307u);
            m.write32(x, 0u - 131000u);
            CHECK_FALSE(finish(0x80, 0x8c073cd6u).active);
            CHECK(m.read32(move.r[15]) == 0u - 131000u);
            CHECK(m.read32(move.r[15] + 4u) == 32307u);
            predict(0x8c074066u, 0u, 64615u);
            CHECK(m.read32(y) == 32308u);
            m.write32(x, 0u - 1u);
            CHECK_FALSE(finish(0x80, 0x8c0740a0u).active);
            CHECK(m.read32(move.r[15]) == 0u - 1u);
        }
        SUBCASE("both platform faces preserve the resolved displacement") {
            for (auto dy : {0u - 65536u, 65535u}) {
                predict(0x8c073caau, 4u << 16, dy * 4u);
                CHECK(m.read32(x) == 2u << 16);
                CHECK(m.read32(y) == dy * 2u);
                m.write32(y, dy);
                CHECK_FALSE(finish(0x80, 0x8c073cd6u).active);
                CHECK(m.read32(move.r[15]) == 2u << 16);
                CHECK(m.read32(move.r[15] + 4u) == dy);
            }
        }
        SUBCASE("misses and rebounds leave the ordinary solver one velocity step") {
            for (auto flags : {0u, 0x20u, 0x40u}) {
                predict(0x8c073caau, 4u << 16, 0u - 3u);
                CHECK(m.read32(x) == 2u << 16);  // A wall three units away is still out of reach.
                const auto expected = m.read32(y);
                const auto sweep = finish(flags, 0x8c073e86u);
                REQUIRE(sweep.active);
                CHECK(sweep.orig_vy == -3);
                CHECK(sweep.half_vx == 2 << 16);
                CHECK(static_cast<unsigned>(sweep.half_vy) == expected);
            }
        }
        SUBCASE("already integrated ground contacts and full steps are unchanged") {
            predict(0x8c0763a2u, 6, 8);
            CHECK(m.read32(x) == 6);
            m.write32(y, 1);
            CHECK_FALSE(finish(0, 0x8c076406u).active);
            CHECK(m.read32(y) == 1);
            m.write32(0x8c372780u, 4);
            REQUIRE(wait() == 2);
            predict(0x8c073caau, 6, 8);
            CHECK(m.read32(x) == 6);
            CHECK(m.read32(y) == 8);
            m.write32(x, 1);
            CHECK_FALSE(finish(0, 0x8c073e86u).active);
            CHECK(m.read32(x) == 1);
        }
    }
    SUBCASE("fixed horizontal backgrounds take half a step only on split combat updates") {
        constexpr auto scene = 0x8c3fb922u;
        m.write16(scene, 15);
        CHECK(p2::background_scroll_dx(m, 0.84375f) == 0.421875f);
        m.write16(scene, 16);
        CHECK(p2::background_scroll_dx(m, 0.875f) == 0.4375f);
        m.write16(scene, 17);
        CHECK(p2::background_scroll_dx(m, 0.875f) == 0.875f);
        m.write16(scene, 16);
        m.write8(0x8c3fb8deu, 1);
        CHECK(p2::background_scroll_dx(m, 0.875f) == 0.875f);
        m.write8(0x8c3fb8deu, 0);
        m.write16(0x8c3fb90cu, 1);
        CHECK(p2::background_scroll_dx(m, 0.875f) == 0.875f);
        m.write16(0x8c3fb90cu, 0);
        m.write32(0x8c372780u, 4);  // Queued render forces a full step.
        REQUIRE(wait() == 2);
        CHECK(p2::background_scroll_dx(m, 0.875f) == 0.875f);
    }
    SUBCASE("a paused request spanning multiple native waits carries a half once") {
        m.write8(0x8c3fc32eu, 1);
        CHECK(wait() == 2);
        CHECK_FALSE(p2::tick_edge());
        m.write8(0x8c3fb93bu, 7);
        CHECK(wait() == 2);
        CHECK(wait() == 2);
        CHECK_FALSE(p2::combat_active());
        m.write8(0x8c3fc32eu, 0);
        m.write8(0x8c3fb93bu, 0xff);
        m.write8(0x8c3fb93du, 0);
        CHECK(wait() == 2);
        m.write8(0x8c3fb93du, 4);
        REQUIRE(wait() == 1);
        CHECK(step());
        CHECK(m.read16(0x8c386946u) == 1);
        REQUIRE(wait() == 1);
        CHECK_FALSE(step());
    }
    SUBCASE("native 1INT cancels the pending half") {
        m.write8(0x8c3fb93bu, 7);
        CHECK(wait() == 2);
        m.write32(0x8c386938u, 0x20000u);
        CHECK(wait() == 2);
        m.write32(0x8c386938u, 0);
        m.write8(0x8c3fb93bu, 0xff);
        REQUIRE(wait() == 1);
        CHECK_FALSE(step());
    }
    SUBCASE("an ungrouped attachment inherits the parent clock, an independent task does not") {
        constexpr auto child = 0x8c3bd0f0u, parent = 0x8c3bca9cu;
        m.write32(child + 0x14u, parent);
        m.write16(parent + 4u, 0xa1u);
        auto deferred = [&](p2::Decision decision) {
            c.r[4] = child;
            const bool held = p2::begin_actor_step(c, m, decision);
            p2::end_actor_step(c, m, nullptr, nullptr);
            return held;
        };
        CHECK(deferred({p2::Decision::Idle, 0}));
        CHECK(deferred({p2::Decision::Launch, 0}));
        m.write16(child + 4u, 0x30u);
        CHECK_FALSE(deferred({}));
        m.write16(child + 4u, 0);
        REQUIRE(wait() == 1);
        REQUIRE(step());
        CHECK_FALSE(deferred({p2::Decision::Idle, 0}));
    }
}

}  // namespace dream::mslug6::patches
