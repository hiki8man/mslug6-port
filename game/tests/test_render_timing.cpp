#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/abi.h"

#include "doctest.h"
#include "game/hooks/runtime.h"
#include "game/patches/registry.h"

namespace dream::mslug6::patches {

TEST_CASE("render timing: release only a late screen task from its own TA callback") {
    const boot::PatchOptions game{"mslug6", true, false};
    auto patch = make_render_timing_patch();
    BareMemory m;
    sh4::Ctx c{};
    constexpr auto task = 0x8c37299cu;
    constexpr auto sp = 0x8ce93000u;
    c.r[2] = 1;
    c.r[14] = task;
    c.r[15] = sp;
    m.write32(sp + 4, 0x8c0213ecu);
    m.write32(sp + 20, task);
    m.write32(task + 8, 1);
    m.write32(task + 0x14, 4);
    m.write32(task + 0x28, 0);
    m.write32(0x8c37392c, 1);
    m.write32(0x8c386928, 0x00600201);
    m.write8(0x8c38692c, 2);
    m.write16(0x8c3fb93a, 0xff06);
    m.write32(0x8c3fb844, 0x8c30b528);

    CHECK_FALSE(start_late_render(c, m));
    CHECK_FALSE(patch->configure(1, {"other", true, false}));
    CHECK_FALSE(start_late_render(c, m));
    REQUIRE(patch->configure(1, game));
    CHECK(start_late_render(c, m));
    CHECK(m.read32(task + 0x14) == 4);
    CHECK(m.read32(0x8c386928) == 0x00600201);
    CHECK(c.cycles == 0);

    SUBCASE("normal play and the other back buffer") {
        m.write16(0x8c3fb93a, 0xff00);
        m.write32(0x8c3fb844, 0x8c30945a);
        m.write32(task + 0x28, 1);
        m.write32(0x8c37392c, 0);
        m.write32(0x8c372750, 1);
        CHECK(start_late_render(c, m));
        m.write32(0x8c37275c, 2);
        CHECK_FALSE(start_late_render(c, m));
    }
    SUBCASE("unrelated callback or another ready job") {
        c.r[12] = 1;
        CHECK_FALSE(start_late_render(c, m));
        c.r[12] = 0;
        m.write32(sp + 20, task - 0x230);
        CHECK_FALSE(start_late_render(c, m));
        m.write32(sp + 20, task);
        m.write32(sp + 4, 0x8c021300);
        CHECK_FALSE(start_late_render(c, m));
        c.r[15] = 0;
        CHECK_FALSE(start_late_render(c, m));
    }
    SUBCASE("on time, single-VBlank, loading or stalled") {
        for (auto ticks : {0x00600200u, 0x00600101u, 0x00600202u}) {
            m.write32(0x8c386928, ticks);
            CHECK_FALSE(start_late_render(c, m));
        }
        m.write32(0x8c386928, 0x00600201);
        m.write8(0x8c38692c, 5);
        CHECK_FALSE(start_late_render(c, m));
        m.write8(0x8c38692c, 2);
        m.write16(0x8c3fb93a, 0xff07);
        CHECK_FALSE(start_late_render(c, m));
        m.write16(0x8c3fb93a, 0xff06);
        m.write32(0x8c3fb844, 0);
        CHECK_FALSE(start_late_render(c, m));
    }
    SUBCASE("busy, allocated, displayed or non-screen target") {
        for (auto addr : {0x8c37391cu, 0x8c372750u, 0x8c37275cu}) {
            m.write32(addr, 1);
            CHECK_FALSE(start_late_render(c, m));
            m.write32(addr, 0);
        }
        m.write32(task + 0x28, 1);
        CHECK_FALSE(start_late_render(c, m));
        m.write32(task + 0x28, 32);
        CHECK_FALSE(start_late_render(c, m));
        m.write32(task + 0x28, 0);
        m.write32(task + 8, 0);
        CHECK_FALSE(start_late_render(c, m));
    }
    SUBCASE("disabled or destroyed") {
        CHECK_FALSE(patch->configure(0, game));
        CHECK_FALSE(start_late_render(c, m));
        REQUIRE(patch->configure(1, game));
        patch.reset();
        CHECK_FALSE(start_late_render(c, m));
    }
}

}  // namespace dream::mslug6::patches
