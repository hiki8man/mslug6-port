// PowerVR2 texture decoding (WP2.3 step 4). Textures are built here by hand in each hardware
// layout and decoded back, so a failure names the format rather than pointing at a whole frame.
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "dream/render/texture.h"

#include "doctest.h"

namespace {

using namespace dream::render;
using u32 = std::uint32_t;
constexpr u32 kStrideSel = 1u << 25;

std::vector<std::uint8_t> vram(std::size_t bytes = 64 * 1024) {
    return std::vector<std::uint8_t>(bytes, 0);
}

void put16(std::vector<std::uint8_t>& v, std::size_t offset, std::uint16_t value) {
    v[offset] = static_cast<std::uint8_t>(value);
    v[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}

// Builds a texture control word. `address` is a byte offset and must be 8-byte aligned.
u32 make_tcw(u32 address, unsigned format, bool twiddled = true, bool vq = false,
             bool mipmapped = false, unsigned palette_select = 0) {
    return ((address >> 3) & 0x1FFFFFu) | (palette_select << 21) |
           (static_cast<u32>(!twiddled) << 26) | (static_cast<u32>(format) << 27) |
           (static_cast<u32>(vq) << 30) | (static_cast<u32>(mipmapped) << 31);
}

// TSP word carrying only the size: width = 8 << u, height = 8 << v.
u32 make_tsp(unsigned u_shift, unsigned v_shift) {
    return (u_shift << 3) | v_shift;
}

// Walk VRAM in address order and scatter to scan lines, independently of twiddle_index().
u32 scan_offset(u32 address, u32 width, u32 height) {
    u32 x = 0, y = 0;
    for (u32 bit = 1; bit < width || bit < height; bit <<= 1) {
        if (bit < height) {
            y |= (address & 1u) * bit;
            address >>= 1;
        }
        if (bit < width) {
            x |= (address & 1u) * bit;
            address >>= 1;
        }
    }
    return y * width + x;
}

}  // namespace

TEST_CASE("texture: the twiddled order interleaves y and x, y first") {
    // On a square texture this is the usual Morton order.
    CHECK(twiddle_index(0, 0, 8, 8) == 0);
    CHECK(twiddle_index(0, 1, 8, 8) == 1);
    CHECK(twiddle_index(1, 0, 8, 8) == 2);
    CHECK(twiddle_index(1, 1, 8, 8) == 3);
    CHECK(twiddle_index(0, 2, 8, 8) == 4);
    CHECK(twiddle_index(2, 0, 8, 8) == 8);
    CHECK(twiddle_index(2047, 2047, 2048, 2048) == 0x3FFFFFu);
    // Every texel of a square texture maps to a distinct index covering the whole range.
    std::vector<bool> seen(64, false);
    for (u32 y = 0; y < 8; ++y)
        for (u32 x = 0; x < 8; ++x) {
            const u32 i = twiddle_index(x, y, 8, 8);
            REQUIRE(i < 64);
            CHECK_FALSE(seen[i]);
            seen[i] = true;
        }
    // A rectangular texture: the narrow dimension runs out first and the wide one continues.
    std::vector<bool> seen2(32, false);
    for (u32 y = 0; y < 4; ++y)
        for (u32 x = 0; x < 8; ++x) {
            const u32 i = twiddle_index(x, y, 8, 4);
            REQUIRE(i < 32);
            CHECK_FALSE(seen2[i]);
            seen2[i] = true;
        }
}

TEST_CASE("texture: packed 16-bit output preserves every address bit at all TSP sizes") {
    for (u32 tsp = 0; tsp < 64; ++tsp) {
        CAPTURE(tsp);
        TextureInfo info;
        REQUIRE(describe_texture(make_tcw(8, 1), tsp, 0, info));
        auto mem = vram(info.address + info.size_bytes());
        std::vector<std::uint16_t> expected(info.width * info.height), packed;
        for (u32 i = 0; i < expected.size(); ++i) {
            const auto word = static_cast<std::uint16_t>((i * 2654435761u) >> 16);
            put16(mem, info.address + i * 2, word);
            expected[scan_offset(i, info.width, info.height)] = word;
        }
        REQUIRE(decode_texture_16bit(info, mem.data(), mem.size(), packed));
        CHECK(packed == expected);
        CHECK_FALSE(decode_texture_16bit(info, mem.data(), mem.size() - 1, packed));
    }
}

TEST_CASE("texture: palette fast path and mip fallback match independently ordered indices") {
    std::array<u32, 1024> palette{};
    for (u32 i = 0; i < palette.size(); ++i) palette[i] = i * 2654435761u;
    for (u32 fmt : {5u, 6u}) {
        for (u32 tsp : {make_tsp(0, 7), make_tsp(7, 0), make_tsp(2, 2)}) {
            CAPTURE(fmt);
            CAPTURE(tsp);
            const bool mip = tsp == make_tsp(2, 2);
            TextureInfo info;
            REQUIRE(describe_texture(make_tcw(8, fmt, true, false, mip, 63), tsp, 0, info));
            const u32 base = info.address + (mip ? (fmt == 5 ? 172u : 344u) : 0u);
            auto mem = vram(info.address + info.size_bytes());
            std::vector<std::uint8_t> expected(info.width * info.height), indices;
            std::vector<u32> colors(expected.size()), pixels;
            for (u32 i = 0; i < expected.size(); ++i) {
                const u32 pos = scan_offset(i, info.width, info.height);
                const u32 value = (i * 2654435761u) >> (fmt == 5 ? 28 : 24);
                expected[pos] = static_cast<std::uint8_t>(value);
                colors[pos] = palette[info.palette_base + value];
                if (fmt == 5)
                    mem[base + i / 2] |= static_cast<std::uint8_t>(value << (4 * (i & 1)));
                else
                    mem[base + i] = expected[pos];
            }
            REQUIRE(decode_texture(info, mem.data(), mem.size(), palette.data(), pixels));
            CHECK(pixels == colors);
            CHECK_FALSE(decode_texture(info, mem.data(), mem.size() - 1, palette.data(), pixels));
            REQUIRE(decode_palette_indices(info, mem.data(), mem.size(), indices) == !mip);
            if (!mip) {
                CHECK(indices == expected);
                CHECK_FALSE(decode_palette_indices(info, mem.data(), mem.size() - 1, indices));
            }
        }
    }
}

TEST_CASE("texture: malformed block layouts and truncated addresses fail before row writes") {
    auto mem = vram();
    std::vector<u32> pixels;
    std::vector<std::uint8_t> indices;
    std::vector<std::uint16_t> words;
    TextureInfo info;
    for (u32 width : {0u, 7u, 10u, 1025u}) {
        info.width = width;
        info.format = PixelFormat::Palette4;
        CHECK_FALSE(decode_palette_indices(info, mem.data(), mem.size(), indices));
        info.format = PixelFormat::Rgb565;
        CHECK_FALSE(decode_texture_16bit(info, mem.data(), mem.size(), words));
    }
    info.width = 8;
    info.address = 0xfffffff8u;
    CHECK_FALSE(decode_texture_16bit(info, mem.data(), mem.size(), words));
    info.format = PixelFormat::Palette8;
    CHECK_FALSE(decode_palette_indices(info, mem.data(), mem.size(), indices));
    info.vq = true;
    CHECK_FALSE(decode_texture(info, mem.data(), mem.size(), nullptr, pixels));
}

TEST_CASE("texture: the word pair describes size, format and layout") {
    TextureInfo info;
    REQUIRE(describe_texture(make_tcw(0x8000, 1), make_tsp(2, 1), 0, info));
    CHECK(info.width == 32);
    CHECK(info.height == 16);
    CHECK(info.address == 0x8000);
    CHECK(info.format == PixelFormat::Rgb565);
    CHECK(info.twiddled);
    CHECK_FALSE(info.vq);
    CHECK(info.size_bytes() == 32 * 16 * 2);

    // Scan order is available to a plain 16-bit texture.
    REQUIRE(describe_texture(make_tcw(0, 0, /*twiddled=*/false), make_tsp(0, 0), 0, info));
    CHECK_FALSE(info.twiddled);
    // But an indexed texture is always twiddled, whatever the bit says.
    REQUIRE(describe_texture(make_tcw(0, 6, /*twiddled=*/false), make_tsp(0, 0), 0, info));
    CHECK(info.twiddled);
    CHECK(info.indexed());
    // As is a compressed one.
    REQUIRE(
        describe_texture(make_tcw(0, 0, /*twiddled=*/false, /*vq=*/true), make_tsp(0, 0), 0, info));
    CHECK(info.twiddled);

    // A palette selector picks a window of palette memory: 16 entries for 4-bit, 256 for 8-bit.
    REQUIRE(describe_texture(make_tcw(0, 5, true, false, false, /*palette_select=*/3),
                             make_tsp(0, 0), 0, info));
    CHECK(info.palette_base == 48);
    // An 8-bit texture has only four palette windows, so only the selector's top two bits count.
    REQUIRE(describe_texture(make_tcw(0, 6, true, false, false, /*palette_select=*/8),
                             make_tsp(0, 0), 0, info));
    CHECK(info.palette_base == 0);
    REQUIRE(describe_texture(make_tcw(0, 6, true, false, false, /*palette_select=*/32),
                             make_tsp(0, 0), 0, info));
    CHECK(info.palette_base == 512);

    // The reserved format is refused rather than guessed at.
    CHECK_FALSE(describe_texture(make_tcw(0, 7), make_tsp(0, 0), 0, info));
}

TEST_CASE("texture: gpu palette index decoding and cache key ignore palette selection") {
    auto mem = vram();
    std::vector<std::uint32_t> pal(1024, 0);
    for (u32 i = 0; i < 1024; ++i) pal[i] = 0xFF000000u | (i * 0x010101u & 0x00FFFFFFu);

    // Palette4 8x8 at offset 0x100.
    for (u32 i = 0; i < 32; ++i)
        mem[0x100 + i] = static_cast<std::uint8_t>((i & 15u) | (((15u - (i & 15u)) & 15u) << 4));
    const u32 tcw4_a = make_tcw(0x100, 5, true, false, false, 1);
    const u32 tcw4_b = make_tcw(0x100, 5, true, false, false, 5);
    const u32 tsp = make_tsp(0, 0);
    TextureInfo info4;
    REQUIRE(describe_texture(tcw4_a, tsp, 0, info4));
    CHECK(is_gpu_palette_eligible(info4, false));
    CHECK_FALSE(is_gpu_palette_eligible(info4, true));
    CHECK(gpu_palette_cache_key(tcw4_a, tsp, 0) == gpu_palette_cache_key(tcw4_b, tsp, 0));
    CHECK(palette_base_from_tcw(tcw4_b, info4.format) == 80);

    std::vector<std::uint8_t> idx;
    std::vector<std::uint32_t> rgba;
    REQUIRE(decode_palette_indices(info4, mem.data(), mem.size(), idx));
    REQUIRE(decode_texture(info4, mem.data(), mem.size(), pal.data(), rgba));
    REQUIRE(idx.size() == 64);
    for (std::size_t i = 0; i < 64; ++i) {
        CHECK(idx[i] < 16);
        CHECK(pal[info4.palette_base + idx[i]] == rgba[i]);
    }

    // Palette8 8x8 at offset 0x200.
    for (u32 i = 0; i < 64; ++i) mem[0x200 + i] = static_cast<std::uint8_t>(i * 3u);
    const u32 tcw8_a = make_tcw(0x200, 6, true, false, false, 0);
    const u32 tcw8_b = make_tcw(0x200, 6, true, false, false, 48);
    TextureInfo info8;
    REQUIRE(describe_texture(tcw8_a, tsp, 0, info8));
    CHECK(is_gpu_palette_eligible(info8, false));
    CHECK(gpu_palette_cache_key(tcw8_a, tsp, 0) == gpu_palette_cache_key(tcw8_b, tsp, 0));
    CHECK(palette_base_from_tcw(tcw8_b, info8.format) == 768);
    REQUIRE(decode_palette_indices(info8, mem.data(), mem.size(), idx));
    REQUIRE(decode_texture(info8, mem.data(), mem.size(), pal.data(), rgba));
    for (std::size_t i = 0; i < 64; ++i) CHECK(pal[info8.palette_base + idx[i]] == rgba[i]);

    // Index hash ignores palette changes.
    const auto h1 = texture_index_hash(info8, mem.data(), mem.size());
    pal[768] ^= 0x00112233u;
    CHECK(texture_index_hash(info8, mem.data(), mem.size()) == h1);
}

TEST_CASE("texture: only scan-order StrideSel uses TEXT_CONTROL bits 4..0") {
    u32 regs[0x100 / 4]{};
    CHECK(texture_stride_from_regs(nullptr) == 0);
    CHECK(texture_stride_from_regs(regs) == 0);
    regs[0x0E4 / 4] = 0xFFFFFFFFu;
    CHECK(texture_stride_from_regs(regs) == 992);
    regs[0x0E4 / 4] = 0xFFFFFFF4u;
    const auto pitch = texture_stride_from_regs(regs);
    REQUIRE(pitch == 640);
    const auto tsp = make_tsp(7, 6);
    TextureInfo info;
    const auto scan = make_tcw(0, 1, false);
    REQUIRE(describe_texture(scan | kStrideSel | (1u << 31), tsp, pitch, info));
    CHECK_FALSE(info.twiddled);
    CHECK_FALSE(info.mipmapped);
    CHECK(info.width == 1024);
    CHECK(info.height == 512);
    CHECK(info.row_pitch() == 640);
    REQUIRE(describe_texture(scan | kStrideSel, tsp, 0, info));
    CHECK(info.row_pitch() == 1024);
    REQUIRE(describe_texture(scan, tsp, pitch, info));
    CHECK(info.stride == 0);
    REQUIRE(describe_texture(make_tcw(0, 1) | kStrideSel, tsp, pitch, info));
    CHECK(info.twiddled);
    CHECK(info.stride == 0);
    REQUIRE(describe_texture(make_tcw(0, 1, false, true) | kStrideSel, tsp, pitch, info));
    CHECK(info.twiddled);
    CHECK(info.stride == 0);

    // Both control bits belong to the palette selector on indexed textures.
    for (u32 format : {5u, 6u}) {
        const auto tcw = make_tcw(0, format, true, false, false, 63);
        REQUIRE(describe_texture(tcw, make_tsp(1, 1), pitch, info));
        CHECK(info.twiddled);
        CHECK(info.stride == 0);
        CHECK(info.width == 16);
        CHECK(info.palette_base == (format == 5 ? 1008u : 768u));
        CHECK(info.size_bytes() == (format == 5 ? 128u : 256u));
    }
}

TEST_CASE("texture: short scan-order pitch overlaps rows and preserves the full UV width") {
    TextureInfo info;
    REQUIRE(describe_texture(make_tcw(8, 1, false) | kStrideSel, make_tsp(3, 0), 32, info));
    REQUIRE(info.size_bytes() == (7 * 32 + 64) * 2);
    auto v = vram(info.address + info.size_bytes());
    put16(v, info.address + 32 * 2, 0xF800u);
    put16(v, v.size() - 2, 0x07E0u);
    std::vector<u32> pixels;
    REQUIRE(decode_texture(info, v.data(), v.size(), nullptr, pixels));
    REQUIRE(pixels.size() == 64 * 8);
    CHECK(pixels[32] == 0xFF0000FFu);
    CHECK(pixels[64] == pixels[32]);
    CHECK(pixels.back() == 0xFF00FF00u);
    CHECK_FALSE(decode_texture(info, v.data(), v.size() - 1, nullptr, pixels));
}

TEST_CASE("texture: wide pitch covers the last dirty page and skips padding for content hashes") {
    TextureInfo info;
    REQUIRE(describe_texture(make_tcw(8, 2, false) | kStrideSel, make_tsp(0, 0), 640, info));
    REQUIRE(info.size_bytes() == (7 * 640 + 8) * 2);
    auto v = vram(info.address + info.size_bytes());
    const auto hash = [&] { return texture_content_hash(info, v.data(), v.size(), nullptr); };
    const auto initial = hash();
    put16(v, info.address + 8 * 2, 0xFFFFu);
    CHECK(hash() == initial);
    put16(v, v.size() - 2, 0x8F00u);
    CHECK(hash() != initial);
    std::vector<u32> pixels;
    REQUIRE(decode_texture(info, v.data(), v.size(), nullptr, pixels));
    REQUIRE(pixels.size() == 8 * 8);
    CHECK(pixels[8] == 0u);
    CHECK(pixels.back() == 0x880000FFu);
    CHECK_FALSE(decode_texture(info, v.data(), v.size() - 1, nullptr, pixels));
}

TEST_CASE("texture: linear YUV422 advances by the pitch in texels between rows") {
    TextureInfo info;
    REQUIRE(describe_texture(make_tcw(0, 3, false) | kStrideSel, make_tsp(0, 0), 32, info));
    auto v = vram((7 * 32 + 8) * 2);
    put16(v, v.size() - 4, 0x4080u);
    put16(v, v.size() - 2, 0xC080u);
    std::vector<u32> pixels;
    REQUIRE(decode_texture(info, v.data(), v.size(), nullptr, pixels));
    REQUIRE(pixels.size() == 8 * 8);
    CHECK(pixels[62] == 0xFF404040u);
    CHECK(pixels[63] == 0xFFC0C0C0u);
    CHECK_FALSE(decode_texture(info, v.data(), v.size() - 1, nullptr, pixels));
}

TEST_CASE("texture: the three 16-bit formats expand to full-range RGBA") {
    auto v = vram();
    TextureInfo info;
    // 1555: opaque white, then transparent black.
    REQUIRE(describe_texture(make_tcw(0, 0, /*twiddled=*/false), make_tsp(0, 0), 0, info));
    put16(v, 0, 0xFFFFu);
    put16(v, 2, 0x0000u);
    std::vector<u32> pixels;
    std::uint32_t palette[1024] = {};
    REQUIRE(decode_texture(info, v.data(), v.size(), palette, pixels));
    CHECK(pixels[0] == 0xFFFFFFFFu);  // opaque white
    CHECK((pixels[1] >> 24) == 0u);   // transparent

    // 565: full red has no alpha channel, so alpha is opaque.
    REQUIRE(describe_texture(make_tcw(0, 1, false), make_tsp(0, 0), 0, info));
    put16(v, 0, 0xF800u);
    REQUIRE(decode_texture(info, v.data(), v.size(), palette, pixels));
    CHECK(pixels[0] == 0xFF0000FFu);  // RGBA: r=255, a=255

    // 4444: each nibble scales by 17 so 0xF becomes 255.
    REQUIRE(describe_texture(make_tcw(0, 2, false), make_tsp(0, 0), 0, info));
    put16(v, 0, 0x8F00u);  // a=8, r=15, g=0, b=0
    REQUIRE(decode_texture(info, v.data(), v.size(), palette, pixels));
    CHECK((pixels[0] & 0xFFu) == 255u);          // red
    CHECK(((pixels[0] >> 24) & 0xFFu) == 136u);  // alpha 8 * 17
}

TEST_CASE("texture: a twiddled texture reads back in scan order") {
    auto v = vram(1024 * 2);
    std::array<u32, 1024> words{};
    for (u32 i = 0; i < words.size(); ++i) {
        const auto word = static_cast<std::uint16_t>((i * 2654435761u) >> 16);
        put16(v, i * 2, word);
        words[scan_offset(i, 16, 64)] = word;
    }
    std::vector<u32> pixels;
    std::vector<u32> expected(words.size());
    for (u32 fmt : {0u, 1u, 2u}) {
        TextureInfo info;
        REQUIRE(describe_texture(make_tcw(0, fmt), make_tsp(1, 3), 0, info));
        unpack_palette(words.data(), static_cast<PaletteFormat>(fmt), expected.data());
        REQUIRE(decode_texture(info, v.data(), v.size(), nullptr, pixels));
        CHECK(pixels == expected);
    }
}

TEST_CASE("texture: a mipmapped 16-bit texture's base level follows the chain and its padding") {
    // Three texels of padding, then the levels from 1x1 up: a 32x32 base level starts at
    // 6 + 2 * (1 + 4 + 16 + 64 + 256) = 688 bytes.
    auto v = vram();
    TextureInfo info;
    REQUIRE(
        describe_texture(make_tcw(0, 1, true, false, /*mipmapped=*/true), make_tsp(2, 2), 0, info));
    REQUIRE(info.width == 32);
    // The smaller levels hold white, so a base level read from the wrong place shows it.
    const u32 base = 688;
    for (u32 i = 0; i < base; i += 2) put16(v, i, 0xFFFFu);
    for (u32 y = 0; y < 32; ++y)
        for (u32 x = 0; x < 32; ++x)
            put16(v, base + twiddle_index(x, y, 32, 32) * 2,
                  static_cast<std::uint16_t>((y << 11) | x));
    std::vector<u32> pixels;
    std::uint32_t palette[1024] = {};
    REQUIRE(decode_texture(info, v.data(), v.size(), palette, pixels));
    // Red carries y and blue carries x.
    CHECK((pixels[0] & 0x00FF00FFu) == 0u);
    unsigned wrong = 0;
    for (u32 y = 0; y < 32; ++y)
        for (u32 x = 0; x < 32; ++x) {
            const u32 p = pixels[y * 32 + x];
            if (((p & 0xFFu) >> 3) != y || (((p >> 16) & 0xFFu) >> 3) != x)
                ++wrong;
        }
    CHECK(wrong == 0);
    // The chain ends where the base level ends.
    CHECK(info.size_bytes() == base + 32u * 32u * 2u);
}

TEST_CASE("texture: a mipmapped 8-bit texture's base level follows three bytes of padding") {
    // 3 + (1 + 4 + 16 + 64 + 256) = 344 bytes before a 32x32 base level, 1368 bytes in all.
    auto v = vram();
    std::uint32_t palette_ram[1024] = {};
    for (unsigned i = 0; i < 1024; ++i) palette_ram[i] = 0xFF000000u | (i * 7u);
    std::uint32_t palette[1024];
    unpack_palette(palette_ram, PaletteFormat::Argb8888, palette);
    TextureInfo info;
    REQUIRE(
        describe_texture(make_tcw(0, 6, true, false, /*mipmapped=*/true), make_tsp(2, 2), 0, info));
    REQUIRE(info.width == 32);
    // The smaller levels hold index 255, which no base-level texel uses.
    const u32 base = 344;
    for (u32 i = 0; i < base; ++i) v[i] = 255;
    for (u32 y = 0; y < 32; ++y)
        for (u32 x = 0; x < 32; ++x)
            v[base + twiddle_index(x, y, 32, 32)] = static_cast<std::uint8_t>((y * 32 + x) % 255);
    std::vector<u32> pixels;
    REQUIRE(decode_texture(info, v.data(), v.size(), palette, pixels));
    CHECK(pixels[0] == palette[0]);
    unsigned wrong = 0;
    for (u32 i = 0; i < 32 * 32; ++i)
        if (pixels[i] != palette[i % 255])
            ++wrong;
    CHECK(wrong == 0);
    CHECK(info.size_bytes() == base + 32u * 32u);
}

TEST_CASE("texture: indexed formats look up palette memory") {
    auto v = vram();
    std::uint32_t palette_ram[1024] = {};
    // Palette memory in 8888: entry n is a distinct colour.
    for (unsigned i = 0; i < 1024; ++i) palette_ram[i] = 0xFF000000u | (i * 7u);
    std::uint32_t palette[1024];
    unpack_palette(palette_ram, PaletteFormat::Argb8888, palette);

    TextureInfo info;
    // 8-bit indexed, palette window 2 (entries 512..767): selectors 32 to 47 pick it.
    REQUIRE(describe_texture(make_tcw(0, 6, true, false, false, 32), make_tsp(0, 0), 0, info));
    REQUIRE(info.palette_base == 512);
    for (u32 y = 0; y < 8; ++y)
        for (u32 x = 0; x < 8; ++x)
            v[twiddle_index(x, y, 8, 8)] = static_cast<std::uint8_t>(y * 8 + x);
    std::vector<u32> pixels;
    REQUIRE(decode_texture(info, v.data(), v.size(), palette, pixels));
    for (u32 i = 0; i < 64; ++i) CHECK(pixels[i] == palette[512 + i]);

    // 4-bit indexed: two texels per byte, low nibble first.
    std::fill(v.begin(), v.end(), 0);
    REQUIRE(describe_texture(make_tcw(0, 5, true, false, false, 1), make_tsp(0, 0), 0, info));
    REQUIRE(info.palette_base == 16);
    for (u32 y = 0; y < 8; ++y)
        for (u32 x = 0; x < 8; ++x) {
            const u32 index = twiddle_index(x, y, 8, 8);
            const std::uint8_t value = static_cast<std::uint8_t>((y + x) & 0xFu);
            if (index & 1u)
                v[index / 2] = static_cast<std::uint8_t>((v[index / 2] & 0x0Fu) | (value << 4));
            else
                v[index / 2] = static_cast<std::uint8_t>((v[index / 2] & 0xF0u) | value);
        }
    REQUIRE(decode_texture(info, v.data(), v.size(), palette, pixels));
    for (u32 y = 0; y < 8; ++y)
        for (u32 x = 0; x < 8; ++x) CHECK(pixels[y * 8 + x] == palette[16 + ((y + x) & 0xFu)]);
}

TEST_CASE("texture: vector quantisation expands a codebook of 2x2 blocks") {
    auto v = vram();
    TextureInfo info;
    REQUIRE(describe_texture(make_tcw(0, 1, true, /*vq=*/true), make_tsp(1, 1), 0, info));
    REQUIRE(info.width == 16);
    // Codebook entry 5 holds four distinguishable 565 texels.
    const std::uint16_t block[4] = {0xF800u, 0x07E0u, 0x001Fu, 0xFFFFu};  // red, green, blue, white
    for (unsigned t = 0; t < 4; ++t) put16(v, 5 * 8 + t * 2, block[t]);
    // Every 2x2 block of the texture uses entry 5.
    const u32 indices = 256 * 8;
    for (u32 by = 0; by < 8; ++by)
        for (u32 bx = 0; bx < 8; ++bx) v[indices + twiddle_index(bx, by, 8, 8)] = 5;

    std::vector<u32> pixels;
    std::uint32_t palette[1024] = {};
    REQUIRE(decode_texture(info, v.data(), v.size(), palette, pixels));
    // Within a block the four texels are themselves twiddled: (0,0) (0,1) (1,0) (1,1).
    CHECK(pixels[0 * 16 + 0] == 0xFF0000FFu);  // red
    CHECK(pixels[1 * 16 + 0] == 0xFF00FF00u);  // green
    CHECK(pixels[0 * 16 + 1] == 0xFFFF0000u);  // blue
    CHECK(pixels[1 * 16 + 1] == 0xFFFFFFFFu);  // white
    // And the pattern repeats across the whole texture.
    CHECK(pixels[4 * 16 + 6] == 0xFF0000FFu);
}

TEST_CASE("texture: VQ respects all codebook entries, block order and mip boundaries") {
    std::array<u32, 1024> words{}, colors{};
    for (u32 i = 0; i < words.size(); ++i) words[i] = (i * 2654435761u) >> 16;
    for (u32 fmt : {0u, 1u, 2u}) {
        unpack_palette(words.data(), static_cast<PaletteFormat>(fmt), colors.data());
        for (u32 tsp :
             {make_tsp(0, 0), make_tsp(5, 1), make_tsp(1, 5), make_tsp(3, 3), make_tsp(5, 5)}) {
            CAPTURE(fmt);
            CAPTURE(tsp);
            const bool mip = tsp == make_tsp(3, 3);
            TextureInfo info;
            REQUIRE(describe_texture(make_tcw(8, fmt, true, true, mip), tsp, 0, info));
            const u32 end_book = info.address + 2048;
            // The smaller levels of a 64x64 texture use 1 + 1 + 4 + 16 + 64 + 256 bytes.
            const u32 base = end_book + (mip ? 342 : 0);
            auto mem = vram(info.address + info.size_bytes());
            for (u32 i = 0; i < words.size(); ++i)
                put16(mem, info.address + i * 2, static_cast<std::uint16_t>(words[i]));
            std::vector<u32> expected(info.width * info.height), pixels;
            const u32 columns = info.width / 2;
            for (u32 i = 0; i < expected.size() / 4; ++i) {
                const auto code = static_cast<std::uint8_t>(255 - i + (i >> 8) * 37);
                mem[base + i] = code;
                const u32 block = scan_offset(i, columns, info.height / 2);
                const u32 pos = (block / columns) * 2 * info.width + (block % columns) * 2;
                expected[pos] = colors[code * 4];
                expected[pos + 1] = colors[code * 4 + 2];
                expected[pos + info.width] = colors[code * 4 + 1];
                expected[pos + info.width + 1] = colors[code * 4 + 3];
            }
            REQUIRE(decode_texture(info, mem.data(), mem.size(), nullptr, pixels));
            CHECK(pixels == expected);
            CHECK_FALSE(decode_texture(info, mem.data(), mem.size() - 1, nullptr, pixels));
            CHECK_FALSE(decode_texture(info, mem.data(), end_book - 1, nullptr, pixels));
        }
    }
}

TEST_CASE("texture: twiddled YUV indexes pairs at half width") {
    TextureInfo info;
    REQUIRE(describe_texture(make_tcw(8, 3), make_tsp(0, 3), 0, info));
    auto mem = vram(info.address + info.size_bytes());
    std::vector<u32> expected(info.width * info.height), pixels;
    for (u32 i = 0; i < expected.size() / 2; ++i) {
        const u32 pos = 2 * scan_offset(i, info.width / 2, info.height);
        for (u32 lane : {0u, 1u}) {
            const auto grey = static_cast<std::uint8_t>(((2 * i + lane) * 2654435761u) >> 24);
            put16(mem, info.address + 4 * i + 2 * lane,
                  static_cast<std::uint16_t>(128u | (grey << 8)));
            expected[pos + lane] = 0xFF000000u | (0x010101u * grey);
        }
    }
    REQUIRE(decode_texture(info, mem.data(), mem.size(), nullptr, pixels));
    CHECK(pixels == expected);
    CHECK_FALSE(decode_texture(info, mem.data(), mem.size() - 1, nullptr, pixels));
}

TEST_CASE("texture: YUV pairs share their chroma") {
    auto v = vram();
    TextureInfo info;
    REQUIRE(describe_texture(make_tcw(0, 3, /*twiddled=*/false), make_tsp(0, 0), 0, info));
    // Neutral chroma and two different luminances: the result is grey, darker then lighter.
    for (u32 i = 0; i < 8 * 8 / 2; ++i) {
        v[i * 4 + 0] = 128;  // u
        v[i * 4 + 1] = 64;   // y0
        v[i * 4 + 2] = 128;  // v
        v[i * 4 + 3] = 192;  // y1
    }
    std::vector<u32> pixels;
    std::uint32_t palette[1024] = {};
    REQUIRE(decode_texture(info, v.data(), v.size(), palette, pixels));
    CHECK((pixels[0] & 0xFFu) == 64u);
    CHECK(((pixels[0] >> 8) & 0xFFu) == 64u);
    CHECK((pixels[1] & 0xFFu) == 192u);
    CHECK((pixels[0] >> 24) == 255u);
}

TEST_CASE("texture: a texture that would read past video memory is refused") {
    std::vector<std::uint8_t> tiny(64, 0);
    TextureInfo info;
    REQUIRE(describe_texture(make_tcw(0, 1, false), make_tsp(3, 3), 0, info));  // 64x64
    std::vector<u32> pixels;
    std::uint32_t palette[1024] = {};
    CHECK_FALSE(decode_texture(info, tiny.data(), tiny.size(), palette, pixels));
}

TEST_CASE("texture: the size a texture occupies bounds the cache's invalidation range") {
    // Used to decide whether a frame written back into video memory has overwritten a cached
    // texture. Guessing low there leaves a stale texture on screen, so a mipmapped texture counts
    // its whole chain and every bound rounds up.
    TextureInfo info;
    info.width = 64;
    info.height = 64;
    info.format = PixelFormat::Rgb565;
    info.mipmapped = false;
    CHECK(info.size_bytes() == 64u * 64u * 2u);
    info.mipmapped = true;
    CHECK(info.size_bytes() > 64u * 64u * 2u);
    CHECK(info.size_bytes() <= 64u * 64u * 2u * 3u / 2u);

    info.mipmapped = false;
    info.format = PixelFormat::Palette4;
    CHECK(info.size_bytes() == 64u * 64u / 2u);
    info.format = PixelFormat::Palette8;
    CHECK(info.size_bytes() == 64u * 64u);

    info.vq = true;
    info.format = PixelFormat::Rgb565;
    CHECK(info.size_bytes() == 256u * 8u + 64u * 64u / 4u);  // codebook plus one index per block
}

TEST_CASE("texture: pre-hashed palette banks match the raw palette content hash") {
    auto mem = vram();
    std::array<std::uint32_t, 1024> palette{};
    for (u32 i = 0; i < 1024; ++i) palette[i] = 0xFF000000u | (i * 2654435761u & 0x00FFFFFFu);
    for (u32 i = 0; i < 128; ++i) mem[0x100 + i] = static_cast<std::uint8_t>(i * 5u + 1u);

    PaletteHashes hashes{};
    compute_palette_hashes(palette, hashes);

    TextureInfo info4;
    REQUIRE(describe_texture(make_tcw(0x100, 5, true, false, false, 7), make_tsp(1, 1), 0, info4));
    TextureInfo info8;
    REQUIRE(describe_texture(make_tcw(0x100, 6, true, false, false, 32), make_tsp(1, 1), 0, info8));

    const auto h4 = texture_content_hash(info4, mem.data(), mem.size(), palette.data());
    const auto h8 = texture_content_hash(info8, mem.data(), mem.size(), palette.data());
    CHECK(h4 == texture_content_hash(info4, mem.data(), mem.size(), hashes));
    CHECK(h8 == texture_content_hash(info8, mem.data(), mem.size(), hashes));

    // Changing a single entry in the selected bank must invalidate both overloads identically.
    palette[info4.palette_base + 15] ^= 0x00102030u;
    compute_palette_hashes(palette, hashes);
    const auto h4_after = texture_content_hash(info4, mem.data(), mem.size(), palette.data());
    CHECK(h4_after != h4);
    CHECK(h4_after == texture_content_hash(info4, mem.data(), mem.size(), hashes));
    CHECK(texture_content_hash(info8, mem.data(), mem.size(), hashes) == h8);

    palette[info8.palette_base + 200] ^= 0x00010203u;
    compute_palette_hashes(palette, hashes);
    const auto h8_after = texture_content_hash(info8, mem.data(), mem.size(), palette.data());
    CHECK(h8_after != h8);
    CHECK(h8_after == texture_content_hash(info8, mem.data(), mem.size(), hashes));
}

TEST_CASE("texture: native 16-bit decoding preserves packed texels across layouts") {
    auto mem = vram();
    std::vector<std::uint16_t> out;

    // Eligibility checks across formats and flags.
    for (u32 fmt : {0u, 1u, 2u}) {
        TextureInfo info;
        REQUIRE(describe_texture(make_tcw(0, fmt, false), make_tsp(0, 0), 0, info));
        CHECK(is_native_16bit_eligible(info, false));
        CHECK_FALSE(is_native_16bit_eligible(info, true));
        REQUIRE(describe_texture(make_tcw(0, fmt, true, true), make_tsp(0, 0), 0, info));
        CHECK_FALSE(is_native_16bit_eligible(info, false));
        CHECK_FALSE(decode_texture_16bit(info, mem.data(), mem.size(), out));
        REQUIRE(describe_texture(make_tcw(0, fmt, true, false, true), make_tsp(0, 0), 0, info));
        CHECK_FALSE(is_native_16bit_eligible(info, false));
        CHECK_FALSE(decode_texture_16bit(info, mem.data(), mem.size(), out));
    }
    for (u32 fmt : {3u, 4u, 5u, 6u}) {
        TextureInfo info;
        REQUIRE(describe_texture(make_tcw(0, fmt, true), make_tsp(0, 0), 0, info));
        CHECK_FALSE(is_native_16bit_eligible(info, false));
        CHECK_FALSE(decode_texture_16bit(info, mem.data(), mem.size(), out));
    }

    // Linear 16-bit (Argb1555, Rgb565, Argb4444).
    for (u32 fmt : {0u, 1u, 2u}) {
        TextureInfo info;
        REQUIRE(describe_texture(make_tcw(0x40, fmt, false), make_tsp(0, 0), 0, info));
        for (u32 i = 0; i < 64; ++i)
            put16(mem, 0x40 + i * 2, static_cast<std::uint16_t>(0x1234u + i * 0x0111u + fmt));
        REQUIRE(decode_texture_16bit(info, mem.data(), mem.size(), out));
        REQUIRE(out.size() == 64);
        for (u32 i = 0; i < 64; ++i)
            CHECK(out[i] == static_cast<std::uint16_t>(0x1234u + i * 0x0111u + fmt));
    }

    // Wide-stride linear Argb4444.
    {
        TextureInfo info;
        REQUIRE(describe_texture(make_tcw(8, 2, false) | kStrideSel, make_tsp(0, 0), 32, info));
        auto stride_mem = vram(info.address + info.size_bytes());
        for (u32 y = 0; y < 8; ++y)
            for (u32 x = 0; x < 8; ++x)
                put16(stride_mem, info.address + (y * 32 + x) * 2,
                      static_cast<std::uint16_t>((y << 8) | (x << 4) | 0xFu));
        REQUIRE(decode_texture_16bit(info, stride_mem.data(), stride_mem.size(), out));
        REQUIRE(out.size() == 64);
        for (u32 y = 0; y < 8; ++y)
            for (u32 x = 0; x < 8; ++x)
                CHECK(out[y * 8 + x] == static_cast<std::uint16_t>((y << 8) | (x << 4) | 0xFu));
        CHECK_FALSE(decode_texture_16bit(info, stride_mem.data(), stride_mem.size() - 1, out));
    }

    // Twiddled Rgb565.
    {
        TextureInfo info;
        REQUIRE(describe_texture(make_tcw(0x100, 1, true), make_tsp(1, 0), 0, info));
        for (u32 y = 0; y < 8; ++y)
            for (u32 x = 0; x < 16; ++x)
                put16(mem, 0x100 + twiddle_index(x, y, 16, 8) * 2,
                      static_cast<std::uint16_t>((y << 11) | (x << 5) | (x ^ y)));
        REQUIRE(decode_texture_16bit(info, mem.data(), mem.size(), out));
        REQUIRE(out.size() == 128);
        for (u32 y = 0; y < 8; ++y)
            for (u32 x = 0; x < 16; ++x)
                CHECK(out[y * 16 + x] ==
                      static_cast<std::uint16_t>((y << 11) | (x << 5) | (x ^ y)));
    }
}
