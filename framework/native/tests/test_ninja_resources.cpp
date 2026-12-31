#include <bit>
#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "native/ninja/context.h"
#include "native/ninja/matrix.h"
#include "native/ninja/palette.h"
#include "native/ninja/texture.h"
#include "native/sdk.h"

namespace {

using namespace dream::native::ninja;
using dream::mem::DcMemory;
using dream::native::timing::Path;
using dream::sh4::Ctx;

constexpr unsigned table = 0x8c001000;
constexpr unsigned current = 0x8c001400;
constexpr unsigned tex = 0x8c001800;
constexpr unsigned handle = 0x8c001a00;
constexpr unsigned data = 0x8c002000;
constexpr unsigned sp = 0x8c003000;
constexpr unsigned palette = 0x005f9000;

Ctx setup() {
    Ctx c{};
    for (unsigned i = 0; i < 16; ++i) c.r[i] = 0x11100000u | i;
    c.r[15] = sp;
    c.next_event = 1000;
    c.pr = 0x8c001234;
    return c;
}

TEST_CASE("Ninja context selects 48-byte records, preserving the unused word and unrelated bits") {
    DcMemory m;
    auto c = setup();
    c.r[4] = 2;
    REQUIRE(set_current_context(c, m, Path{8}, table, current));
    const auto ctx = table + 96;
    CHECK(c.r[4] == ctx);
    CHECK(m.read32(current) == ctx);
    m.write32(ctx + 44, 0x76543210);
    REQUIRE(init_context(c, m, Path{17}));
    CHECK(m.read32(ctx) == 0x808c0000u);
    CHECK(m.read32(ctx + 8) == 0x949004c0u);
    CHECK(m.read32(ctx + 16) == m.read32(ctx + 8));
    CHECK(m.read32(ctx + 36) == 0x20000000u);
    CHECK(m.read32(ctx + 40) == 0);
    CHECK(m.read32(ctx + 44) == 0x76543210u);
    for (auto field :
         {ContextField::TextureFilter, ContextField::TextureClamp, ContextField::Fog}) {
        const auto old = m.read32(ctx + 8);
        c.r[4] = ~static_cast<unsigned>(field);
        REQUIRE(set_context_field(c, m, Path{11}, current, field));
        CHECK(m.read32(ctx + 8) == (old | c.r[4]));
        CHECK(c.r[0] == m.read32(ctx + 8));
        CHECK(c.r[3] == ctx);
    }
    c.r[4] = 65;
    REQUIRE(set_palette_bank(c, m, Path{11}, current));
    CHECK(m.read32(ctx + 12) == (1u << 21));
    CHECK(c.cycles == 69);
    c.next_event = c.cycles + 11;
    const auto before = c;
    CHECK_FALSE(set_palette_bank(c, m, Path{11}, current));
    CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
}

TEST_CASE("Ninja palette list keeps the tail branch, raw selector and both bank widths") {
    DcMemory m;
    m.write32(current, table);
    m.write32(table + 40, data);
    m.write32(data, data + 4);
    m.write32(data + 4 + 2 * 12 + 8, tex);
    m.write32(tex + 12, handle);
    constexpr Path costs{8, 1, 4, 1, 4, 1, 4, 1, 3, 2, 1, 13};
    for (unsigned type = 4; type <= 8; ++type) {
        auto c = setup();
        c.r[4] = 2;
        c.r[5] = 87;
        REQUIRE(palette_bank_num(c, m, Path{14}, current));
        CHECK(c.r[4] == tex);
        CHECK(m.read32(sp - 4) == tex);
        CHECK(c.cycles == 0);
        m.write32(handle + 4, type << 24);
        m.write32(tex + 4, ~0u);
        const auto before = c;
        if (type == 4) {
            CHECK_FALSE(set_palette_bank_ln(c, m, costs));
            CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
            CHECK(m.read32(tex + 4) == ~0u);
            continue;
        }
        REQUIRE(set_palette_bank_ln(c, m, costs));
        const auto selector = (87u & (type < 7 ? 63u : 48u)) << 21;
        CHECK(m.read32(tex + 4) == (0xf81fffffu | selector));
        CHECK(m.read32(tex + 8) == 87);
        CHECK(c.r[6] == selector);
        CHECK(c.cycles == 24 + (type - 5) * 4 - (type >= 7 ? 1u : 0u));
    }
}

TEST_CASE("Ninja palette mode passes the hardware mode to the translated register setter") {
    DcMemory m;
    constexpr Path costs{4, 2, 1, 2, 1, 2, 1, 2, 2, 2, 2, 3, 1, 2, 5};
    constexpr unsigned charges[]{8, 11, 13, 15, 15, 15, 14};
    for (unsigned i = 0; i < 7; ++i) {
        auto c = setup();
        c.r[4] = i;
        REQUIRE(prepare_palette_mode(c, m, costs, data, data + 4));
        CHECK(m.read32(data) == i);
        CHECK(m.read32(data + 4) == (i == 6 ? 32 : 16));
        CHECK(c.r[4] == (i == 6 ? 3 : (i < 3 ? i : 0)));
        CHECK(c.cycles == charges[i]);
    }
}

TEST_CASE("Ninja palette writes word registers and declines a deadline at the loop boundary") {
    DcMemory m;
    dream::mem::RegisterFile regs{palette, 1024};
    m.map_mmio(palette, palette + 4096, &regs);
    m.write32(data, 0xf1018234);
    m.write32(data + 4, 0x89abcdef);
    for (bool half : {true, false}) {
        auto c = setup();
        c.r[4] = half ? 1022 : 0xa05f9ff8u;
        c.r[5] = half ? 0x005f9ff8u : data;
        c.r[6] = half ? 1024 : 2;
        c.r[7] = data;
        c.r[14] = 0xa0000000u;
        const auto transfer = half ? upload_palette16 : upload_palette32;
        const auto costs = half ? Path{6, 2} : Path{4, 3};
        c.next_event = half ? 14 : 11;
        regs.write(palette + 4088, 0, 4);
        const auto before = c;
        CHECK_FALSE(transfer(c, m, costs));
        CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
        CHECK(regs.read(palette + 4088, 4) == 0);
        ++c.next_event;
        REQUIRE(transfer(c, m, costs));
        CHECK(regs.read(palette + 4088, 4) == (half ? 0x8234u : 0xf1018234u));
        CHECK(regs.read(palette + 4092, 4) == (half ? 0xf101u : 0x89abcdefu));
        CHECK(c.cycles == (half ? 12 : 11));
        CHECK(c.t == 1);
    }
    auto c = setup();
    c.r[4] = 0xa05f9ffcu;
    c.r[5] = data;
    c.r[6] = 2;
    CHECK_FALSE(upload_palette32(c, m, Path{4, 3}));
    c.r[4] = table;
    CHECK_FALSE(upload_palette32(c, m, Path{4, 3}));
}

TEST_CASE("Ninja texture lookup and release keep reference counts and scans coherent") {
    DcMemory m;
    m.write32(table, tex);
    m.write32(table + 4, 2);
    m.write32(tex + 24 + 12, handle);
    m.write32(handle, 543);
    constexpr Path search{3, 9, 1, 6, 1, 3, 1, 4, 1, 4};
    constexpr Path release{6, 1, 15, 4, 1, 5, 3};
    auto c = setup();
    c.r[4] = 543;
    c.next_event = 40;
    const auto before = c;
    CHECK_FALSE(find_texture(c, m, search, table, table + 4));
    CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
    c.next_event = 1000;
    REQUIRE(find_texture(c, m, search, table, table + 4));
    CHECK(c.r[0] == 1);
    CHECK(c.r[6] == tex + 24);
    CHECK(c.cycles == 42);
    c.r[4] = tex + 24;
    m.write32(current, 2);
    m.write32(handle + 36, 1);
    m.write32(c.r[4] + 16, 1);
    REQUIRE(release_texture(c, m, release, current));
    CHECK(m.read32(current) == 2);
    CHECK(m.read32(handle) == 543);
    CHECK(c.cycles == 57);
    m.write32(handle + 36, 0);
    m.write32(c.r[4] + 16, 0);
    REQUIRE(release_texture(c, m, release, current));
    CHECK(m.read32(current) == 1);
    CHECK(m.read32(handle) == ~0u);
    CHECK(m.read32(c.r[4] + 12) == 0);
    CHECK(c.cycles == 90);
    c.r[4] = 543;
    REQUIRE(find_texture(c, m, search, table, table + 4));
    CHECK(c.r[0] == ~0u);
    CHECK(c.r[5] == 2);
    CHECK(c.cycles == 133);
}

TEST_CASE("Ninja upload prefixes preserve transfer bounds, guest stack words and AOT fallback") {
    DcMemory m;
    constexpr Path prep{11, 10, 1, 2, 2, 4, 1, 2, 1, 6, 1, 2, 2, 1, 1, 6};
    m.write32(tex, 0x02000002);
    m.write32(tex + 20, 68);
    m.write32(tex + 28, data);
    auto c = setup();
    c.r[4] = tex;
    c.r[6] = 11;
    c.r[7] = 73;
    REQUIRE(prepare_texture_upload(c, m, prep));
    CHECK(c.r[14] == 12);
    CHECK(c.r[12] == 56);
    CHECK(c.r[13] == 72);
    CHECK(c.r[3] == data);
    CHECK(c.r[15] == sp - 28);
    CHECK(m.read32(sp - 28) == 0x02000002u);
    CHECK(m.read32(sp - 24) == 8);
    CHECK(m.read32(sp - 20) == 512);
    CHECK(m.read32(sp - 16) == c.pr);
    CHECK(c.cycles == 38);
    c = setup();
    c.r[4] = tex;
    c.r[6] = 0;
    c.r[7] = 32;
    m.write32(tex, 3);
    CHECK_FALSE(prepare_texture_upload(c, m, prep));
    m.write32(tex, 0);
    c.r[15] = (tex + 12) ^ 0x20000000;
    const auto before = c;
    CHECK_FALSE(prepare_texture_upload(c, m, prep));
    CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
    CHECK(m.read32(tex) == 0);
}

TEST_CASE("Ninja VQ and palette size prefixes preserve the tiny block exception and mip fallback") {
    DcMemory m;
    constexpr Path vq{9, 1, 2, 9, 9, 4, 1, 9};
    constexpr Path pal{8, 1, 2, 9, 1, 2, 2, 5, 5, 1, 6};
    m.write32(tex + 12, 8);
    m.write32(tex + 16, 8);
    m.write32(tex + 8, 0x28000000);
    auto c = setup();
    c.r[4] = tex;
    REQUIRE(size_vq(c, m, vq));
    CHECK(c.macl == 64);
    CHECK(c.r[5] == 32);
    CHECK(c.cycles == 24);
    CHECK(c.r[15] == sp - 12);
    c = setup();
    c.r[4] = tex;
    REQUIRE(size_palettized(c, m, pal));
    CHECK(c.r[6] == 32);
    CHECK(c.cycles == 20);
    CHECK(c.r[15] == sp - 8);
    m.write32(tex + 24, 0x80000000);
    c = setup();
    c.r[4] = tex;
    const auto before = c;
    CHECK_FALSE(size_vq(c, m, vq));
    CHECK_FALSE(size_palettized(c, m, pal));
    CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
}

TEST_CASE("Ninja RAM and XF transforms agree and preserve distinct destination register effects") {
    DcMemory m;
    constexpr Path unit{2, 1, 1, 11, 36};
    constexpr Path transform{4, 10, 25};
    for (unsigned i = 0; i < 16; ++i) m.write32(table + i * 4, i % 5 == 0 ? 0x3f800000u : 0u);
    for (bool xf : {true, false}) {
        auto c = setup();
        c.r[4] = xf ? 0 : tex;
        REQUIRE(unit_matrix(c, m, unit, table));
        CHECK(c.r[5] == table + 64);
        CHECK(c.r[4] == (xf ? 0 : tex + 32));
        CHECK(c.cycles == (xf ? 14 : 39));
        c.r[4] = xf ? 0 : tex;
        c.r[5] = c.r[6] = data;
        for (unsigned i = 0; i < 3; ++i)
            m.write32(data + 4 * i, std::bit_cast<unsigned>(static_cast<float>(i + 2)));
        REQUIRE(calc_point(c, m, transform));
        CHECK(c.r[5] == data + 12);
        CHECK(c.r[6] == (xf ? data : data + 8));
        CHECK(c.cycles == (xf ? 28 : 68));
        for (unsigned i = 0; i < 3; ++i)
            CHECK(m.read32(data + 4 * i) == std::bit_cast<unsigned>(static_cast<float>(i + 2)));
    }
}

TEST_CASE("Ninja matrix stack retains XF payloads, stack limits and precision guards") {
    DcMemory m;
    constexpr Path push{6, 1, 3, 7, 8, 3};
    constexpr Path pop{6, 1, 3, 1, 8, 5};
    auto c = setup();
    c.gbr = table;
    m.write32(table + 384, data);
    m.write32(table + 388, data);
    m.write32(table + 392, data + 64);
    for (unsigned i = 0; i < 16; ++i) c.xf[i] = std::bit_cast<float>(0x7fc00000u + i);
    REQUIRE(push_matrix_ex(c, m, push));
    CHECK(m.read32(table + 388) == data + 64);
    CHECK(c.r[0] == 1);
    CHECK(c.cycles == 25);
    REQUIRE(push_matrix_ex(c, m, push));
    CHECK(c.r[0] == 0);
    for (auto& value : c.xf) value = 0;
    REQUIRE(pop_matrix_ex(c, m, pop));
    CHECK(c.r[0] == 1);
    CHECK(c.cycles == 55);
    for (unsigned i = 0; i < 16; ++i) CHECK(std::bit_cast<unsigned>(c.xf[i]) == 0x7fc00000u + i);
    REQUIRE(pop_matrix_ex(c, m, pop));
    CHECK(c.r[0] == 0);
    c.fpscr = dream::sh4::FPSCR_SZ;
    CHECK_FALSE(push_matrix_ex(c, m, push));
    c.fpscr = dream::sh4::FPSCR_PR;
    CHECK_FALSE(pop_matrix_ex(c, m, pop));
    c.fpscr = 0;
    m.hash_writes = true;
    CHECK_FALSE(push_matrix_ex(c, m, push));
    m.hash_writes = false;
    m.journaling = true;
    CHECK_FALSE(push_matrix_ex(c, m, push));
    m.journaling = false;
    c.gbr = 0xa05f8000;
    CHECK_FALSE(pop_matrix_ex(c, m, pop));
}

}  // namespace
