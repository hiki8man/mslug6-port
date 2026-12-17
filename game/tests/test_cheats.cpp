#include "dream/runtime/memory.h"

#include "doctest.h"
#include "game/hooks/cheats.h"
#include "game/patches/registry.h"

namespace dream::mslug6::cheats {
namespace {

struct Fixture {
    static constexpr std::uint32_t player = 0x8c300000;
    static constexpr std::uint32_t stack = 0x8c400000;
    static constexpr std::uint32_t dips = 0x8c386938;
    BareMemory memory;
    static constexpr std::array factories{make_time,
                                          for_player<make_invincible, 0>,
                                          for_player<make_invincible, 1>,
                                          for_player<make_rush, 0>,
                                          for_player<make_rush, 1>,
                                          for_player<make_ammo, 0>,
                                          for_player<make_ammo, 1>,
                                          for_player<make_grenades, 0>,
                                          for_player<make_grenades, 1>};
    boot::Patches patches{factories};

    Fixture() {
        memory.write32(dips, 0x12345678);
        for (const auto& entry : patches.menu_entries()) {
            CHECK(entry.page == PatchPage::Cheats);
            CHECK(entry.option.default_value == 0);
            CHECK(entry.live);
            CHECK(entry.persistent());
        }
        std::string error;
        REQUIRE(patches.configure("missing-cheats-test.toml", "missing-cheats-test",
                                  {"mslug6", true, false}, error));
    }

    ~Fixture() { CHECK(memory.read32(dips) == 0x12345678); }
};

TEST_CASE_FIXTURE(Fixture, "cheats: shared timer and per-player invincibility and Rush") {
    CHECK_FALSE(freeze_time());
    patches.request_live_change("cheat_time", 1);
    CHECK(freeze_time());
    patches.request_live_change("cheat_p2_invincible", 1);
    CHECK_FALSE(invincible(0));
    CHECK(invincible(1));
    CHECK_FALSE(invincible(255));

    memory.write16(player + 0x6c, 80);
    patches.request_live_change("cheat_p1_rush", 1);
    patches.request_live_change("cheat_p2_rush", 2);
    CHECK(hold_rush(memory, player));
    CHECK(memory.read16(player + 0x6c) == 80);
    CHECK(memory.read16(player + 0x6e) == 0);
    memory.write8(player + 1, 1);
    CHECK(hold_rush(memory, player));
    CHECK(memory.read16(player + 0x6c) == 16384);
    CHECK(memory.read16(player + 0x6e) == 150);
    patches.request_live_change("cheat_p2_rush", 0);
    CHECK_FALSE(hold_rush(memory, player));
}

TEST_CASE_FIXTURE(Fixture, "cheats: only new supply is scaled, never existing stock or sentinels") {
    memory.write8(stack + 50, 2);
    memory.write16(stack + 16, 5);
    memory.write16(stack + 18, 0xffff);
    patches.request_live_change("cheat_p1_ammo", 1);
    patches.request_live_change("cheat_p2_ammo", 4);
    scale_ammo_pickup(memory, stack);
    CHECK(memory.read16(stack + 16) == 8);
    CHECK(memory.read16(stack + 18) == 0xffff);
    CHECK_FALSE(unlimited_ammo(0));
    CHECK(unlimited_ammo(1));
    memory.write8(stack + 51, 1);
    scale_ammo_pickup(memory, stack);
    CHECK(memory.read16(stack + 16) == 8);
    patches.request_live_change("cheat_p2_ammo", 3);
    memory.write16(stack + 18, 600);
    scale_ammo_pickup(memory, stack);
    CHECK(memory.read16(stack + 18) == 999);
    CHECK(memory.read16(stack + 16) == 24);

    patches.request_live_change("cheat_p1_grenades", 3);
    patches.request_live_change("cheat_p2_grenades", 4);
    CHECK(add_grenades(0, 12, 10) == 42);
    CHECK(add_grenades(0, 90, 20) == 99);
    CHECK(add_grenades(1, 12, 10) == 22);
    CHECK_FALSE(unlimited_grenades(0));
    CHECK(unlimited_grenades(1));
}

}  // namespace
}  // namespace dream::mslug6::cheats
