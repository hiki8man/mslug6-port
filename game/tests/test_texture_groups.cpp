#include <cstdint>
#include <cstring>
#include <memory>

#include "dream/runtime/system.h"

#include "doctest.h"
#include "game/patches/texture_groups.h"

namespace dream::mslug6::p2 {
namespace {

using Core = pvr::Core;
using Word = std::uint32_t;
constexpr Word isp = 0x2000;
constexpr Word tile = TextureGroups::end - TextureGroups::tile_bytes;
constexpr Word palette = 0x1fc0;

struct Rig {
    System sys;
    Core core{sys.sched, sys.holly, sys.spg, sys.memory};
    TextureGroups textures;

    Rig() {
        textures.memory = &sys.memory;
        textures.core = &core;
        textures.protect = true;
        core.on_list_change = [this](Word address, Core::ListChange change) {
            textures.list_change(address, change);
        };
        core.texture_handoff = [this](Word address, bool saved, bool screen) {
            return textures.submitted(address, saved, screen);
        };
        // Populate both banks with synthetic surface descriptors.
        for (Word bank = 0; bank < 2; ++bank) {
            const Word list = 0x8c6f9d24u + 8 * bank;
            const Word entries = 0x8c6edd24u + 12 * bank * TextureGroups::slots;
            sys.memory.write32(list, entries);
            sys.memory.write32(list + 4, TextureGroups::slots);
            for (Word i = 0; i < TextureGroups::slots; ++i) {
                const Word index = bank * TextureGroups::slots + i;
                const Word surface = 0x8c700000u + index * 8;
                sys.memory.write32(entries + 12 * i + 8, surface);
                sys.memory.write32(surface + 4, (TextureGroups::base + index * 128) >> 3);
            }
        }
        write(Core::kTaIspBase, isp);
        write(Core::kTaListInit, 0x80000000u);
        write(Core::kParamBase, isp);
    }

    void write(Word offset, Word value) { core.write(Core::kRegBase + offset, value, 4); }

    void queue(std::uint8_t value, Word tsp = 9) {
        const Word tcw = (5u << 27) | (63u << 21) | (tile >> 3);
        const Word packet[8] = {0x828c000au, 0, tsp, tcw};
        core.write_burst(Core::kFifoBase, packet);
        sys.memory.vram()[tile] = value;
        textures.preserve(sys.memory);
    }
};

TEST_CASE("P3 textures: only 16x16 tiles in an intact pair of guest lists are protected") {
    Rig r;
    r.queue(1, 10);  // PAL4, same address, different dimensions.
    CHECK(r.textures.pending.empty());
    r.sys.memory.write32(0x8c6f9d24u + 4, 0);
    r.queue(2);
    CHECK(r.textures.pending.empty());
    r.sys.memory.write32(0x8c6f9d24u + 4, TextureGroups::slots);
    r.textures.preserve(r.sys.memory);
    REQUIRE(r.textures.pending.size() == 1);
    CHECK(r.textures.pending.begin()->second.refs.size() == 1);
    CHECK(r.textures.submitted(isp, false, true).empty());  // no overwritten bytes
    CHECK(r.textures.pending.empty());
}

TEST_CASE("P3 textures: preserve the earliest tile and palette until screen submission") {
    Rig r;
    r.write(palette + 60, 0x12345678u);
    r.queue(7);
    r.sys.memory.vram()[tile] = 8;
    r.write(palette + 60, 0x87654321u);
    r.textures.preserve(r.sys.memory);
    unsigned draws = 0;
    r.core.on_render = [&](const auto&) {
        ++draws;
        const auto ranges = Core::screen_textures(r.core.reg_block());
        REQUIRE(ranges.size() == 2);
        CHECK_FALSE(ranges[0].palette);
        CHECK(ranges[0].offset == tile);
        REQUIRE(ranges[0].bytes.size() == 128);
        CHECK(ranges[0].bytes[0] == 7);
        CHECK(ranges[1].palette);
        CHECK(ranges[1].offset == palette);
        REQUIRE(ranges[1].bytes.size() == 64);
        Word last{};
        std::memcpy(&last, ranges[1].bytes.data() + 60, sizeof(last));
        CHECK(last == 0x12345678u);
    };
    r.write(Core::kStartRender, 1);
    CHECK(draws == 1);
    CHECK(Core::screen_textures(r.core.reg_block()).empty());
    CHECK(r.textures.pending.empty());
    CHECK(r.sys.memory.vram()[tile] == 8);
    CHECK(r.core.reg(palette + 60) == 0x87654321u);
}

TEST_CASE("P3 textures: retire a superseded list, an RTT or a discarded stream") {
    Rig r;
    r.queue(1);
    REQUIRE(r.textures.pending.size() == 1);
    r.write(Core::kTaListInit, 0x80000000u);
    r.queue(2);
    REQUIRE(r.textures.pending.size() == 2);
    r.sys.memory.vram()[tile] = 3;
    SUBCASE("active wins over saved at the same ISP address") {
        r.core.on_render = [&](const auto&) {
            const auto ranges = Core::screen_textures(r.core.reg_block());
            REQUIRE(ranges.size() == 1);
            CHECK(ranges[0].bytes[0] == 2);
        };
        r.write(Core::kStartRender, 1);
    }
    SUBCASE("clear active, consume saved as render-to-texture") {
        r.write(Core::kTaListCont, 1);
        REQUIRE(r.textures.pending.size() == 1);
        r.write(Core::kFbWSof1, 0x01000000u);
        r.core.on_render = [&](const auto&) {
            CHECK(Core::screen_textures(r.core.reg_block()).empty());
        };
        r.write(Core::kStartRender, 1);
    }
    SUBCASE("reset discards both lists") {
        r.core.reset();
    }
    CHECK(r.textures.pending.empty());
}

TEST_CASE("P3 textures: old slots stay readable and pending references survive restore") {
    Rig r;
    Checkpoint old;
    old.value(17u);
    r.textures.capture(old);
    REQUIRE(old.image()->size() == sizeof(Word));
    r.queue(5);
    r.write(Core::kTaListInit, 0x80000000u);
    Checkpoint saved;
    r.textures.capture(saved);
    REQUIRE(saved.image()->size() > sizeof(Word));
    Checkpoint legacy(old.image());
    CHECK(legacy.value(0u) == 17u);
    r.textures.capture(legacy);
    REQUIRE(r.textures.pending.size() == 1);
    legacy.restore();
    CHECK(r.textures.pending.empty());

    r.sys.memory.vram()[tile] = 6;
    Checkpoint disk(saved.image());
    r.textures.capture(disk);
    CHECK(r.textures.pending.empty());
    for (auto* slot : {&saved, &disk}) {
        slot->restore();
        CHECK(r.textures.submitted(isp, false, true).empty());
        const auto ranges = r.textures.submitted(isp, true, true);
        REQUIRE(ranges.size() == 1);
        CHECK(ranges[0].bytes[0] == 5);
        CHECK(r.textures.pending.empty());
    }
    auto broken = std::make_shared<Checkpoint::Buffer>(*saved.image());
    broken->pop_back();
    Checkpoint truncated(broken);
    CHECK_THROWS_AS(r.textures.capture(truncated), Checkpoint::Incompatible);
    CHECK(r.textures.pending.empty());
}

}  // namespace
}  // namespace dream::mslug6::p2
