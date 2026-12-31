// See texture.h.
#include "dream/render/texture.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>

namespace dream::render {

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using s32 = std::int32_t;

// Texture control word (Flycast's TCW union).
constexpr u32 tcw_address(u32 w) {
    return (w & 0x1FFFFFu) << 3;
}  // in 8-byte units
constexpr u32 tcw_stride_sel(u32 w) {
    return (w >> 25) & 1u;
}
constexpr u32 tcw_scan_order(u32 w) {
    return (w >> 26) & 1u;
}
constexpr u32 tcw_pixel_format(u32 w) {
    return (w >> 27) & 7u;
}
constexpr u32 tcw_vq(u32 w) {
    return (w >> 30) & 1u;
}
constexpr u32 tcw_mipmapped(u32 w) {
    return (w >> 31) & 1u;
}
constexpr u32 tcw_palette_select(u32 w) {
    return (w >> 21) & 0x3Fu;
}

// TSP instruction word: the texture's size.
constexpr u32 tsp_tex_v(u32 w) {
    return (w >> 0) & 7u;
}
constexpr u32 tsp_tex_u(u32 w) {
    return (w >> 3) & 7u;
}

u32 pack_rgba(u32 r, u32 g, u32 b, u32 a) {
    return r | (g << 8) | (b << 16) | (a << 24);
}

// The 16-bit formats. Each expands the high bits downwards so that all-ones maps to 255.
u32 unpack_1555(u16 p) {
    const u32 a = (p >> 15) & 1u;
    const u32 r = (p >> 10) & 0x1Fu, g = (p >> 5) & 0x1Fu, b = p & 0x1Fu;
    return pack_rgba((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2), a ? 255u : 0u);
}
u32 unpack_565(u16 p) {
    const u32 r = (p >> 11) & 0x1Fu, g = (p >> 5) & 0x3Fu, b = p & 0x1Fu;
    return pack_rgba((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2), 255u);
}
u32 unpack_4444(u16 p) {
    const u32 a = (p >> 12) & 0xFu, r = (p >> 8) & 0xFu, g = (p >> 4) & 0xFu, b = p & 0xFu;
    return pack_rgba(r * 17u, g * 17u, b * 17u, a * 17u);
}
u32 unpack_8888(u32 p) {
    return pack_rgba((p >> 16) & 0xFFu, (p >> 8) & 0xFFu, p & 0xFFu, (p >> 24) & 0xFFu);
}

// YUV 4:2:2: two texels share a pair of chroma samples, packed as u0 y0 v0 y1 across four bytes.
// The coefficients are Flycast's, which came from the hardware's own conversion.
u32 yuv_to_rgba(s32 y, s32 u, s32 v) {
    u -= 128;
    v -= 128;
    const s32 r = y + v * 11 / 8;
    const s32 g = y - (u * 11 + v * 22) / 32;
    const s32 b = y + u * 110 / 64;
    return pack_rgba(static_cast<u32>(std::clamp(r, 0, 255)),
                     static_cast<u32>(std::clamp(g, 0, 255)),
                     static_cast<u32>(std::clamp(b, 0, 255)), 255u);
}

u16 read16(const u8* p) {
    u16 v;
    std::memcpy(&v, p, 2);
    return v;
}

// One 4 KiB table covers every PVR texture size, including VQ blocks and YUV pairs.
constexpr auto spread_bits = [] {
    std::array<u32, 1024> bits{};
    for (u32 i = 1; i < bits.size(); ++i) bits[i] = (bits[i >> 1] << 2) | (i & 1u);
    return bits;
}();

u32 twiddle_generic(u32 x, u32 y, u32 width, u32 height) {
    u32 rv = 0, shift = 0;
    u32 xs = width >> 1, ys = height >> 1;
    while (xs != 0 || ys != 0) {
        if (ys != 0) {
            rv |= (y & 1u) << shift;
            ys >>= 1;
            y >>= 1;
            ++shift;
        }
        if (xs != 0) {
            rv |= (x & 1u) << shift;
            xs >>= 1;
            x >>= 1;
            ++shift;
        }
    }
    return rv;
}

}  // namespace

std::uint32_t twiddle_index(std::uint32_t x, std::uint32_t y, std::uint32_t width,
                            std::uint32_t height) {
    if (x >= width || y >= height || !std::has_single_bit(width) || !std::has_single_bit(height) ||
        std::min(width, height) > spread_bits.size())
        return twiddle_generic(x, y, width, height);

    // Interleave the low bits (y first) within a square. Only the longer axis
    // can have bits above the mask, selecting a whole square in row order.
    const u32 side = std::min(width, height);
    const u32 mask = side - 1u;
    return (spread_bits[x & mask] << 1) | spread_bits[y & mask] | (((x | y) & ~mask) * side);
}

std::uint32_t TextureInfo::size_bytes() const noexcept {
    // The last scan line contributes only the sampled width. A smaller pitch
    // makes adjacent lines overlap, while a larger pitch leaves gaps.
    if (stride != 0 && height != 0)
        return ((height - 1u) * stride + width) * 2u;
    u32 texels = width * height;
    // A mipmapped texture is followed by its whole chain, each level a quarter of the last, which
    // converges on a third more texels, plus up to three texels of padding. Rounded up: this
    // bounds an invalidation range, and guessing low there means a stale texture, which is the
    // worse way to be wrong.
    if (mipmapped)
        texels += texels / 3u + 3u;
    if (vq)
        return 256u * 8u + texels / 4u;  // codebook plus one index per 2x2 block
    switch (format) {
        case PixelFormat::Palette4:
            return texels / 2u;
        case PixelFormat::Palette8:
            return texels;
        case PixelFormat::Argb1555:
        case PixelFormat::Rgb565:
        case PixelFormat::Argb4444:
        case PixelFormat::Yuv422:
        case PixelFormat::BumpMap:
            return texels * 2u;
        default:
            return 0;
    }
}

std::string TextureInfo::describe() const {
    static const char* kFormats[8] = {"1555", "565",  "4444", "yuv422",
                                      "bump", "pal4", "pal8", "reserved"};
    char buf[160];
    std::snprintf(buf, sizeof buf, "%ux%u %s%s%s%s at 0x%06x", width, height,
                  kFormats[static_cast<unsigned>(format) & 7u], twiddled ? " twiddled" : " linear",
                  vq ? " vq" : "", mipmapped ? " mipmapped" : "", address);
    if (stride)
        return std::string(buf) + " stride " + std::to_string(stride);
    return buf;
}

std::uint32_t texture_stride_from_regs(const std::uint32_t* pvr_regs) noexcept {
    constexpr std::size_t kTextControl = 0x0E4 / 4;
    return pvr_regs ? (pvr_regs[kTextControl] & 31u) * 32u : 0;
}

bool describe_texture(std::uint32_t tcw, std::uint32_t tsp, std::uint32_t stride_width,
                      TextureInfo& out) {
    out = TextureInfo{};
    out.address = tcw_address(tcw);
    out.format = static_cast<PixelFormat>(tcw_pixel_format(tcw));
    out.vq = tcw_vq(tcw) != 0;
    out.width = 8u << tsp_tex_u(tsp);
    out.height = 8u << tsp_tex_v(tsp);
    // TCW bits 25 and 26 select a palette bank for indexed formats. Only
    // uncompressed scan-order textures use StrideSel and ignore the mip bit.
    out.twiddled = out.indexed() || out.vq || tcw_scan_order(tcw) == 0;
    out.mipmapped = out.twiddled && tcw_mipmapped(tcw) != 0;
    if (!out.twiddled && tcw_stride_sel(tcw)) {
        if (stride_width > 31u * 32u || stride_width % 32u != 0)
            return false;
        out.stride = stride_width;
    }

    if (out.format == PixelFormat::Palette4)
        out.palette_base = tcw_palette_select(tcw) << 4;
    else if (out.format == PixelFormat::Palette8)
        // Only the top two bits of the selector matter for an 8-bit texture: palette memory holds
        // four windows of 256 entries, against sixty-four windows of 16 for a 4-bit one.
        out.palette_base = (tcw_palette_select(tcw) >> 4) << 8;

    if (out.format == PixelFormat::Reserved)
        return false;
    if (out.width == 0 || out.height == 0 || out.width > 1024 || out.height > 1024)
        return false;
    // A mipmapped texture must be square and a power of two; the hardware has no other kind.
    if (out.mipmapped && out.width != out.height)
        return false;
    return true;
}

void unpack_palette(const std::uint32_t* palette_ram, PaletteFormat format, std::uint32_t* out) {
    for (unsigned i = 0; i < 1024; ++i) {
        const u32 w = palette_ram[i];
        switch (format) {
            case PaletteFormat::Argb1555:
                out[i] = unpack_1555(static_cast<u16>(w));
                break;
            case PaletteFormat::Rgb565:
                out[i] = unpack_565(static_cast<u16>(w));
                break;
            case PaletteFormat::Argb4444:
                out[i] = unpack_4444(static_cast<u16>(w));
                break;
            case PaletteFormat::Argb8888:
                out[i] = unpack_8888(w);
                break;
        }
    }
}

namespace {

// The block loops below require full Morton squares. Check direct decoder
// callers too, before sizing the output or computing mip and stride offsets.
bool valid_layout(const TextureInfo& info) {
    if (!info.width || !info.height || info.width > 1024 || info.height > 1024 ||
        info.stride > 1024)
        return false;
    if (info.vq && ((info.width | info.height) & 1u))
        return false;
    if (info.format == PixelFormat::Yuv422 && (info.width & 1u))
        return false;
    return !info.twiddled ||
           (!info.stride && std::has_single_bit(info.width) && std::has_single_bit(info.height));
}

// Where the base level of a mipmapped texture starts. The hardware stores the chain smallest
// first, each level a quarter of the next, after a few bytes of padding.
u32 mipmap_base_offset(const TextureInfo& info) {
    if (!info.mipmapped)
        return 0;
    u32 offset = 0;
    for (u32 size = 1; size < info.width; size <<= 1) {
        u32 texels = size * size;
        if (info.vq)
            texels /= 4;  // one index byte per 2x2 block
        else if (info.format == PixelFormat::Palette4)
            texels /= 2;
        else if (info.format != PixelFormat::Palette8)
            texels *= 2;
        offset += texels;
    }
    // The loop counts no bytes for the 1x1 level of a VQ or 4-bit chain. In a VQ chain it is one
    // index byte, with no padding before it. In a 4-bit chain it makes two bytes together with
    // three texels of padding.
    if (info.vq)
        return offset + 1u;
    if (info.format == PixelFormat::Palette4)
        return offset + 2u;
    // A 16- or 8-bit chain starts after three texels. It then ends on an 8-byte boundary, like
    // every texture address. Each of Ikaruga's 16-bit mip levels also matches the next larger level
    // reduced 2x2 only with this padding.
    return offset + (info.format == PixelFormat::Palette8 ? 3u : 6u);
}

u32 unpack_16(PixelFormat format, u16 p) {
    switch (format) {
        case PixelFormat::Argb1555:
            return unpack_1555(p);
        case PixelFormat::Rgb565:
            return unpack_565(p);
        case PixelFormat::Argb4444:
            return unpack_4444(p);
        // A bump map stores a normal as two angles. Until lighting uses it, showing it as a flat
        // mid-grey is honest: it is not colour data and interpreting it as colour looks wrong.
        case PixelFormat::BumpMap:
            return pack_rgba(128, 128, 255, 255);
        default:
            return 0;
    }
}

// VQ stores each block in column order. Arrange its two rows once so that
// decoding an index only needs two contiguous writes to the destination.
struct VqBlock {
    u32 top[2];
    u32 bottom[2];
};

VqBlock unpack_block(PixelFormat format, const u8* entry) {
    return {{unpack_16(format, read16(entry)), unpack_16(format, read16(entry + 4))},
            {unpack_16(format, read16(entry + 2)), unpack_16(format, read16(entry + 6))}};
}

bool decode_vq(const TextureInfo& info, const u8* vram, std::size_t vram_size, u32* out) {
    constexpr u32 entries = 256;
    constexpr u32 entry_bytes = 8;
    const u32 cols = info.width / 2, rows = info.height / 2;
    const std::size_t indices = entries * entry_bytes + mipmap_base_offset(info);
    if (info.address > vram_size || indices > vram_size - info.address ||
        static_cast<std::size_t>(cols) * rows > vram_size - info.address - indices)
        return false;

    const auto* book = vram + info.address;
    const auto* codes = book + indices;
    // Small levels can reference fewer blocks than there are codebook entries.
    const bool expand = cols * rows > entries;
    std::array<VqBlock, entries> blocks;
    if (expand) {
        for (u32 i = 0; i < entries; ++i)
            blocks[i] = unpack_block(info.format, book + i * entry_bytes);
    }
    for (u32 y = 0; y < rows; ++y) {
        auto* top = out + static_cast<std::size_t>(2 * y) * info.width;
        auto* bottom = top + info.width;
        for (u32 x = 0; x < cols; ++x) {
            const u32 index = info.twiddled ? twiddle_index(x, y, cols, rows) : y * cols + x;
            const u32 code = codes[index];
            const auto block =
                expand ? blocks[code] : unpack_block(info.format, book + code * entry_bytes);
            std::memcpy(top + 2 * x, block.top, sizeof block.top);
            std::memcpy(bottom + 2 * x, block.bottom, sizeof block.bottom);
        }
    }
    return true;
}

// In PVR order a 2x2 group occupies four consecutive texels. Resolve one
// address per group and scatter to two adjacent output rows, y bit first.
template <class Pixel, class Visit>
void untwiddle_blocks(u32 width, u32 height, Pixel* dst, Visit visit) {
    for (u32 y = 0; y < height; y += 2) {
        auto* row = dst + static_cast<std::size_t>(y) * width;
        for (u32 x = 0; x < width; x += 2)
            visit(twiddle_index(x, y, width, height), row + x, row + width + x);
    }
}

template <class Pixel, class Lookup>
bool decode_indexed(const TextureInfo& info, const u8* vram, std::size_t vram_size,
                    std::size_t base, Pixel* dst, Lookup lookup) {
    const u32 w = info.width, h = info.height;
    const bool pal4 = info.format == PixelFormat::Palette4;
    const std::size_t texels = static_cast<std::size_t>(w) * h;
    const auto bytes = pal4 ? (texels + 1) / 2 : texels;
    if (base > vram_size || bytes > vram_size - base)
        return false;
    const auto* src = vram + base;
    if (!info.twiddled || w == 1 || h == 1) {
        for (std::size_t i = 0; i < texels; ++i)
            dst[i] = lookup(pal4 ? (src[i / 2] >> (4 * (i & 1))) & 15u : src[i]);
    } else if (pal4) {
        untwiddle_blocks(w, h, dst, [&](u32 i, Pixel* top, Pixel* bottom) {
            const u8 a = src[i / 2], b = src[i / 2 + 1];
            top[0] = lookup(a & 15u);
            bottom[0] = lookup(a >> 4);
            top[1] = lookup(b & 15u);
            bottom[1] = lookup(b >> 4);
        });
    } else {
        untwiddle_blocks(w, h, dst, [&](u32 i, Pixel* top, Pixel* bottom) {
            top[0] = lookup(src[i]);
            bottom[0] = lookup(src[i + 1]);
            top[1] = lookup(src[i + 2]);
            bottom[1] = lookup(src[i + 3]);
        });
    }
    return true;
}

}  // namespace

bool decode_texture(const TextureInfo& info, const std::uint8_t* vram, std::size_t vram_size,
                    const std::uint32_t* palette, std::vector<std::uint32_t>& out) {
    if (!valid_layout(info))
        return false;
    const u32 w = info.width, h = info.height, pitch = info.row_pitch();
    out.assign(static_cast<std::size_t>(w) * h, 0);
    if (info.format == PixelFormat::Reserved)
        return false;
    if (info.vq)
        return decode_vq(info, vram, vram_size, out.data());

    const u32 offset = mipmap_base_offset(info);
    if (info.address > vram_size || offset > vram_size - info.address)
        return false;
    const std::size_t base = static_cast<std::size_t>(info.address) + offset;

    switch (info.format) {
        case PixelFormat::Palette4:
        case PixelFormat::Palette8:
            if (!palette ||
                info.palette_base > (info.format == PixelFormat::Palette4 ? 1008u : 768u))
                return false;
            return decode_indexed(info, vram, vram_size, base, out.data(),
                                  [&](u32 i) { return palette[info.palette_base + i]; });
        case PixelFormat::Yuv422: {
            if ((info.stride ? info.size_bytes() : w * h * 2) > vram_size - base)
                return false;
            // Two texels per four bytes. Twiddled YUV is stored as pairs, so the pair index is
            // twiddled over half the width.
            for (u32 y = 0; y < h; ++y)
                for (u32 x = 0; x < w; x += 2) {
                    const u32 pair =
                        info.twiddled ? twiddle_index(x / 2, y, w / 2, h) : (y * pitch + x) / 2;
                    const u8* p = vram + base + static_cast<std::size_t>(pair) * 4;
                    const s32 u = p[0], y0 = p[1], v = p[2], y1 = p[3];
                    out[static_cast<std::size_t>(y) * w + x] = yuv_to_rgba(y0, u, v);
                    if (x + 1 < w)
                        out[static_cast<std::size_t>(y) * w + x + 1] = yuv_to_rgba(y1, u, v);
                }
            return true;
        }
        case PixelFormat::Argb1555:
        case PixelFormat::Rgb565:
        case PixelFormat::Argb4444:
        case PixelFormat::BumpMap: {
            if ((info.stride ? info.size_bytes() : w * h * 2) > vram_size - base)
                return false;
            for (u32 y = 0; y < h; ++y)
                for (u32 x = 0; x < w; ++x) {
                    const u32 index = info.twiddled ? twiddle_index(x, y, w, h) : y * pitch + x;
                    out[static_cast<std::size_t>(y) * w + x] = unpack_16(
                        info.format, read16(vram + base + static_cast<std::size_t>(index) * 2));
                }
            return true;
        }
        default:
            return false;
    }
}

bool decode_palette_indices(const TextureInfo& info, const std::uint8_t* vram,
                            std::size_t vram_size, std::vector<std::uint8_t>& out) {
    if (!info.indexed() || info.vq || info.mipmapped || !valid_layout(info))
        return false;
    out.resize(static_cast<std::size_t>(info.width) * info.height);
    return decode_indexed(info, vram, vram_size, info.address, out.data(),
                          [](u32 i) { return static_cast<u8>(i); });
}

bool decode_texture_16bit(const TextureInfo& info, const std::uint8_t* vram, std::size_t vram_size,
                          std::vector<std::uint16_t>& out) {
    if (!is_native_16bit_eligible(info, false) || !valid_layout(info))
        return false;
    const u32 w = info.width, h = info.height, pitch = info.row_pitch();
    const u32 base = info.address;
    const u32 needed = info.stride ? info.size_bytes() : w * h * 2u;
    if (base > vram_size || needed > vram_size - base)
        return false;
    out.resize(static_cast<std::size_t>(w) * h);
    if (!info.twiddled || w == 1 || h == 1) {
        for (u32 y = 0; y < h; ++y)
            std::memcpy(out.data() + static_cast<std::size_t>(y) * w,
                        vram + base + static_cast<std::size_t>(y) * pitch * 2u,
                        static_cast<std::size_t>(w) * 2u);
        return true;
    }
    untwiddle_blocks(w, h, out.data(), [&](u32 i, u16* top, u16* bottom) {
        const u8* src = vram + base + i * 2u;
        top[0] = read16(src);
        bottom[0] = read16(src + 2);
        top[1] = read16(src + 4);
        bottom[1] = read16(src + 6);
    });
    return true;
}

namespace {

// 4-lane accumulator breaks the serial FNV-1a dependency chain on larger textures
// without adding an external hashing dependency.
std::uint64_t hash_bytes(std::uint64_t h, const void* ptr, std::size_t n) noexcept {
    constexpr std::uint64_t kPrime = 1099511628211ull;
    const auto* p = static_cast<const std::uint8_t*>(ptr);
    if (n >= 32) {
        std::uint64_t h0 = h, h1 = h ^ 0x9e3779b97f4a7c15ull;
        std::uint64_t h2 = h ^ 0xbf58476d1ce4e5b9ull, h3 = h ^ 0x94d049bb133111ebull;
        while (n >= 32) {
            std::uint64_t v0, v1, v2, v3;
            std::memcpy(&v0, p, 8);
            std::memcpy(&v1, p + 8, 8);
            std::memcpy(&v2, p + 16, 8);
            std::memcpy(&v3, p + 24, 8);
            h0 = (h0 ^ v0) * kPrime;
            h1 = (h1 ^ v1) * kPrime;
            h2 = (h2 ^ v2) * kPrime;
            h3 = (h3 ^ v3) * kPrime;
            p += 32;
            n -= 32;
        }
        h = (((h0 ^ h1) * kPrime) ^ ((h2 ^ h3) * kPrime)) * kPrime;
    }
    while (n >= 8) {
        std::uint64_t v;
        std::memcpy(&v, p, 8);
        h = (h ^ v) * kPrime;
        p += 8;
        n -= 8;
    }
    while (n--) h = (h ^ *p++) * kPrime;
    return h;
}

std::uint64_t hash_vram_region(const TextureInfo& info, const std::uint8_t* vram,
                               std::size_t vram_size) noexcept {
    std::uint64_t h = 14695981039346656037ull;
    const std::uint32_t bytes = info.size_bytes();
    if (bytes > 0 && static_cast<std::size_t>(info.address) + bytes <= vram_size) {
        const auto* source = vram + info.address;
        if (info.stride > info.width) {
            // Row gaps can contain unrelated data on the same dirty pages.
            for (u32 y = 0; y < info.height; ++y)
                h = hash_bytes(h, source + y * info.stride * 2u, info.width * 2u);
        } else {
            h = hash_bytes(h, source, bytes);
        }
    }
    return h;
}

}  // namespace

void compute_palette_hashes(std::span<const std::uint32_t, 1024> palette,
                            PaletteHashes& out) noexcept {
    constexpr std::uint64_t kSeed = 14695981039346656037ull;
    for (std::size_t bank = 0; bank < out.bank16.size(); ++bank)
        out.bank16[bank] =
            hash_bytes(kSeed, palette.data() + bank * 16, 16 * sizeof(std::uint32_t));
    for (std::size_t bank = 0; bank < out.bank256.size(); ++bank)
        out.bank256[bank] =
            hash_bytes(kSeed, palette.data() + bank * 256, 256 * sizeof(std::uint32_t));
}

std::uint64_t texture_index_hash(const TextureInfo& info, const std::uint8_t* vram,
                                 std::size_t vram_size) noexcept {
    return hash_vram_region(info, vram, vram_size);
}

std::uint64_t texture_content_hash(const TextureInfo& info, const std::uint8_t* vram,
                                   std::size_t vram_size,
                                   const PaletteHashes& palette_hashes) noexcept {
    std::uint64_t h = hash_vram_region(info, vram, vram_size);
    if (info.format == PixelFormat::Palette4)
        h = (h ^ palette_hashes.bank16[(info.palette_base >> 4) & 63u]) * 1099511628211ull;
    else if (info.format == PixelFormat::Palette8)
        h = (h ^ palette_hashes.bank256[(info.palette_base >> 8) & 3u]) * 1099511628211ull;
    return h;
}

// Fast content hash over the texture's raw VRAM bytes and (for indexed formats) its
// palette slice, inspired by Demul's per-texture CRC check: skips CPU decode and GPU upload
// whenever a 4 KB dirty page touches neighbouring tiles whose bytes did not actually change.
std::uint64_t texture_content_hash(const TextureInfo& info, const std::uint8_t* vram,
                                   std::size_t vram_size, const std::uint32_t* palette) noexcept {
    constexpr std::uint64_t kSeed = 14695981039346656037ull;
    constexpr std::uint64_t kPrime = 1099511628211ull;
    std::uint64_t h = hash_vram_region(info, vram, vram_size);
    if (info.format == PixelFormat::Palette4) {
        const std::uint64_t pal_hash =
            hash_bytes(kSeed, palette + info.palette_base, 16 * sizeof(std::uint32_t));
        h = (h ^ pal_hash) * kPrime;
    } else if (info.format == PixelFormat::Palette8) {
        const std::uint64_t pal_hash =
            hash_bytes(kSeed, palette + info.palette_base, 256 * sizeof(std::uint32_t));
        h = (h ^ pal_hash) * kPrime;
    }
    return h;
}

}  // namespace dream::render
