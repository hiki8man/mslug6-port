#include <array>
#include <bit>
#include <cstdint>
#include <cstring>

#include "dream/runtime/pvr/vertex_layout.h"

#include "doctest.h"

namespace {
using Word = std::uint32_t;
using dream::pvr::VertexLayout;
using dream::pvr::VertexLayoutSpec;

struct LayoutFixture {
    std::array<std::uint8_t, 4096> ram{};
    static constexpr Word config = 0x8c000100;
    static constexpr Word descriptor = 0x8c0000e0;
    static constexpr Word buffer = 0x8c000c00;
    void word(Word field, Word value) {
        std::memcpy(ram.data() + (config & 0xffffff) + field, &value, sizeof(value));
    }
    explicit LayoutFixture(VertexLayoutSpec spec = {}) {
        word(0, spec.config_size);
        word(4, 0x100010);
        const Word field = spec.descriptor_offset;
        word(field, descriptor);
        word(field + 4, 2);
        word(field + 8, buffer);
        word(field + 12, 1024);
        word(field + 16, 1);
        word(field + 44, std::bit_cast<Word>(100.0f));
    }
};

TEST_CASE("vertex layout: accept the registered shared pass with a direct opaque list") {
    LayoutFixture f;
    const auto result = VertexLayout::inspect(f.ram, f.config);
    REQUIRE(result.has_value());
    CHECK(result->offset == 0xc00);
    CHECK(result->bytes == 1024);
    f.word(0x24, 0xac0000e0);
    f.word(0x2c, 0x0c000c00);
    f.word(0x4c, std::bit_cast<Word>(3.125f));
    f.word(0x50, std::bit_cast<Word>(90.625f));
    f.word(0x54, std::bit_cast<Word>(3.125f));
    f.word(0x58, std::bit_cast<Word>(3.125f));
    const auto before = f.ram;
    REQUIRE(VertexLayout::inspect(f.ram, f.config).has_value());
    CHECK(f.ram == before);
}

TEST_CASE(
    "vertex layout: alternate offsets and separate descriptors require explicit registration") {
    constexpr VertexLayoutSpec spec{0x200, 0x28, 0};
    LayoutFixture f(spec);
    f.word(spec.descriptor_offset, 0x8c000400);
    CHECK_FALSE(VertexLayout::inspect(f.ram, f.config));
    CHECK_FALSE(VertexLayout::inspect(f.ram, f.config, {0x200, 0x28, 32}));
    CHECK(VertexLayout::inspect(f.ram, f.config, spec).has_value());
    f.word(spec.descriptor_offset, 0xac000100);  // alias of config
    CHECK_FALSE(VertexLayout::inspect(f.ram, f.config, spec));
    f.word(spec.descriptor_offset, 0xac000c20);  // alias of buffer
    CHECK_FALSE(VertexLayout::inspect(f.ram, f.config, spec));
}

TEST_CASE("vertex layout: reject unsupported modes, malformed percentages and invalid ranges") {
    LayoutFixture f;
    CHECK_FALSE(VertexLayout::inspect({}, f.config));
    CHECK_FALSE(VertexLayout::inspect(f.ram, 0xe0000100));
    CHECK_FALSE(VertexLayout::inspect(f.ram, f.config + 1));
    CHECK_FALSE(VertexLayout::inspect(f.ram, 0x8c000f00));
    CHECK_FALSE(VertexLayout::inspect(f.ram, f.config, {0x1f8, 0xfffffff0, 32}));
    CHECK_FALSE(VertexLayout::inspect(f.ram, f.config, {0x1f8, 0x1f0, 32}));
    const auto valid = f.ram;
    const Word invalid[][2] = {
        {0, 0},
        {4, 0x100000},
        {4, 0x100050},
        {0x24, 0},
        {0x28, 1},
        {0x2c, 0x04000c00},
        {0x2c, f.buffer + 1},
        {0x2c, 0x8cffffe0},
        {0x2c, 0xac000200},
        {0x30, 0},
        {0x30, 33},
        {0x30, 1056},
        {0x30, 0xffffffe0},
        {0x34, 2},
        {0x38, 1},
        {0x3c, f.buffer},
        {0x40, 32},
        {0x44, 2},
        {0x48, 0x42c80000},
        {0x50, 0x7fc00000},
        {0x50, 0xff800000},
        {0x50, 0},
        {0x50, 1},
        {0x50, 0x42c60000},
        {0x54, 0x42000000},
    };
    for (const auto& [field, value] : invalid) {
        CAPTURE(field);
        CAPTURE(value);
        f.ram = valid;
        f.word(field, value);
        CHECK_FALSE(VertexLayout::inspect(f.ram, f.config));
    }
}
}  // namespace
