#include <string_view>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/memory.h"
#include "dream/runtime/sh4/abi.h"

#include "doctest.h"
#include "game/hooks/runtime.h"
#include "game/patches/registry.h"

namespace dream::mslug6::patches {

TEST_CASE("map preload: old setting, explicit override and accurate loading") {
    auto patch = make_map_preload_patch();
    const auto& menu = patch->menu();
    CHECK(menu.configured_value({}) == 1);
    PatchSettings settings{{"fast_section_112", false}};
    CHECK(menu.configured_value(settings) == 0);
    settings["map_resource_preload"] = true;
    CHECK(menu.configured_value(settings) == 1);
    CHECK_FALSE(patch->configure(1, {"mslug6", true, true}));
    CHECK_FALSE(patch->configure(0, {"mslug6", true, false}));
}

TEST_CASE("map preload: reuse only a completed animation index at a script switch") {
    auto patch = make_map_preload_patch();
    REQUIRE(patch->configure(1, {"mslug6", true, false}));
    BareMemory m;
    sh4::Ctx c{};
    constexpr auto table = 0x8cb4a2e0u;
    constexpr auto name = 0x8c247cd0u;
    constexpr auto cursor = 0x8c309d48u;
    const auto put_name = [&](std::uint32_t address, std::string_view text) {
        for (const auto ch : text) m.write8(address++, static_cast<std::uint8_t>(ch));
        m.write8(address, 0);
    };
    c.gbr = 0x8c00f000u;
    c.r[15] = 0x8c00ef00u;
    m.write32(c.r[15], 1);
    m.write8(c.r[15] + 7, 1);
    m.write32(0x8c368bbc, 0xffffffff);
    m.write32(0x8c367790, table);
    m.write32(0x8c31f508, name);
    put_name(name, "MS6_MAPANM.afs");
    put_name(table + 16, "MS6_MAPANM.afs");
    m.write32(table + 8, 13);
    m.write16(table + 12, 13);
    m.write32(table + 64, 0x12345678);
    m.write32(0x8cb49e60, 0xfffffffe);
    m.write32(0x8c3fb844, cursor);
    m.write16(cursor, 0x14);
    m.write16(cursor + 2, 7);
    c.r[4] = c.r[5] = 1;
    CHECK_FALSE(reuse_map_resources(c, m));
    remember_map_partition(c, m);

    SUBCASE("successful open and checkpoint restore") {
        Checkpoint snapshot;
        patch->capture(snapshot);
        c.r[5] = name;
        before_partition_open(c, m);
        c.r[5] = 1;
        CHECK_FALSE(reuse_map_resources(c, m));
        snapshot.restore();
        CHECK(reuse_map_resources(c, m));
        CHECK(c.r[0] == 255);
        CHECK(c.cycles == 0);
    }
    SUBCASE("clear, setup, unrelated commands or invalid script address") {
        m.write16(cursor + 2, 0xffff);
        CHECK_FALSE(reuse_map_resources(c, m));
        m.write16(cursor + 2, 7);
        m.write32(0x8cb49e60, 0xffffffff);
        CHECK_FALSE(reuse_map_resources(c, m));
        m.write32(0x8cb49e60, 0xfffffffe);
        m.write16(cursor, 0x19);
        CHECK_FALSE(reuse_map_resources(c, m));
        m.write32(0x8c3fb844, 0xdeadbeef);
        CHECK_FALSE(reuse_map_resources(c, m));
    }
    SUBCASE("changed animation data or unknown archive stays untouched") {
        m.write32(table + 64, 42);
        CHECK_FALSE(reuse_map_resources(c, m));
        put_name(table + 16, "OTHER.afs");
        CHECK_FALSE(reuse_map_resources(c, m));
        CHECK(m.read32(table + 64) == 42);
        CHECK(c.r[0] == 0);
    }
    SUBCASE("mission 5 can replace a closed MAPWRI only at a valid switch") {
        c.r[5] = name + 16;
        put_name(c.r[5], "MS6_MAPWRI.afs");
        before_partition_open(c, m);
        put_name(table + 16, "MS6_MAPWRI.afs");
        m.write32(table + 64, 42);
        c.r[5] = 1;
        for (const auto addr : {0x8cb49e84u, 0x8c368bb8u, 0x8c368bbcu, 0x8c367790u, table + 8}) {
            const auto saved = m.read32(addr);
            m.write32(addr, 1);
            CHECK_FALSE(reuse_map_resources(c, m));
            CHECK(m.read32(table + 64) == 42);
            m.write32(addr, saved);
        }
        CHECK(reuse_map_resources(c, m));
        CHECK(m.read32(table + 64) == 0x12345678);
        CHECK(reuse_map_resources(c, m));
    }
}

}  // namespace dream::mslug6::patches
