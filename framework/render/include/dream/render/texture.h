// PowerVR2 texture decoding (WP2.3 step 4). Device-independent: video memory and a palette in,
// 32-bit RGBA out, so it is unit-tested on every CI runner with no GPU.
//
// A texture is described by two hardware words. The texture control word says where it is and how
// its pixels are encoded; the TSP instruction word says how big it is and how it is sampled. Four
// things vary independently and all four combine:
//
//   * the pixel format: 16-bit ARGB1555, RGB565 or ARGB4444, YUV422, a bump map, or a 4- or 8-bit
//     index into palette memory;
//   * the layout: twiddled (a Morton order that keeps nearby texels near in memory) or a plain
//     scan order, which is only available to non-palette, non-compressed textures;
//   * vector quantisation, which stores a 256-entry codebook of 2x2 blocks and then one index
//     byte per block;
//   * mipmaps, which put the smaller levels before the base level.
//
// Reference: Flycast's core/rend/texconv.cpp and TexCache.cpp (GPL-2.0, ADR 1).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace dream::render {

enum class PixelFormat : unsigned {
    Argb1555 = 0,
    Rgb565 = 1,
    Argb4444 = 2,
    Yuv422 = 3,
    BumpMap = 4,
    Palette4 = 5,
    Palette8 = 6,
    Reserved = 7
};

// How palette memory itself is encoded (the PAL_RAM_CTRL register).
enum class PaletteFormat : unsigned { Argb1555 = 0, Rgb565 = 1, Argb4444 = 2, Argb8888 = 3 };

// Everything the decoder needs, worked out from the two hardware words and TEXT_CONTROL.
struct TextureInfo {
    std::uint32_t address = 0;            // byte offset into the 64-bit view of video memory
    std::uint32_t width = 8, height = 8;  // logical size for UVs and the uploaded image
    PixelFormat format = PixelFormat::Argb1555;
    bool twiddled = true;
    bool vq = false;
    bool mipmapped = false;
    std::uint32_t stride = 0;        // scan-order row pitch in texels, zero uses width
    std::uint32_t palette_base = 0;  // first palette entry for an indexed texture

    bool indexed() const noexcept {
        return format == PixelFormat::Palette4 || format == PixelFormat::Palette8;
    }
    std::uint32_t row_pitch() const noexcept { return stride ? stride : width; }
    // Bytes the texture occupies, for the cache's invalidation range. Zero when unknown.
    std::uint32_t size_bytes() const noexcept;
    std::string describe() const;
};

// Decide once per texture, before choosing a cache key, upload format or atlas worker.
// A callback without a selector needs CPU-decoded RGBA for all textures.
struct TextureTransform {
    using Callback = std::function<void(const TextureInfo&, std::uint64_t, std::span<std::uint32_t>)>;
    using Filter = bool (*)(const TextureInfo&);

    TextureTransform() = default;
    template <class F>
        requires (!std::is_same_v<std::remove_cvref_t<F>, TextureTransform> &&
                  std::is_constructible_v<Callback, F>)
    TextureTransform(F&& callback, Filter selector = nullptr)
        : apply(std::forward<F>(callback)), filter(selector) {}

    bool matches(const TextureInfo& info) const {
        return apply && (!filter || filter(info));
    }

    Callback apply;
    Filter filter = nullptr;
};

// TEXT_CONTROL bits 0..4 count blocks of 32 texels.
std::uint32_t texture_stride_from_regs(const std::uint32_t* pvr_regs) noexcept;

// `stride_width` is the row pitch in texels from the TEXT_CONTROL register, used only by stride
// textures. Returns false when the words describe something the decoder cannot handle.
bool describe_texture(std::uint32_t tcw, std::uint32_t tsp, std::uint32_t stride_width,
                      TextureInfo& out);

// Decodes into `out` as RGBA8888, `width * height` texels, row 0 at the top. `palette` is the
// 1024-entry palette memory already unpacked to RGBA8888 (see unpack_palette). Returns false when
// the texture would read outside video memory or the format is not supported.
bool decode_texture(const TextureInfo& info, const std::uint8_t* vram, std::size_t vram_size,
                    const std::uint32_t* palette, std::vector<std::uint32_t>& out);

// Returns true when an indexed texture can stay as 8-bit palette indices on the GPU and resolve
// its colour through a 1024-entry palette LUT in the fragment shader.
inline bool is_gpu_palette_eligible(const TextureInfo& info, bool has_transform) noexcept {
    return info.indexed() && !info.vq && !info.mipmapped && !has_transform;
}

// Extracts the palette-select base offset encoded in a TCW word for an indexed texture format.
inline std::uint32_t palette_base_from_tcw(std::uint32_t tcw, PixelFormat format) noexcept {
    const std::uint32_t sel = (tcw >> 21) & 0x3Fu;
    return format == PixelFormat::Palette4 ? (sel << 4) : ((sel & 0x30u) << 4);
}

// Decodes a non-VQ, non-mipmapped Palette4 or Palette8 texture into raw 8-bit palette indices
// (`width * height` bytes, row 0 at the top) without expanding the palette on the CPU.
bool decode_palette_indices(const TextureInfo& info, const std::uint8_t* vram,
                            std::size_t vram_size, std::vector<std::uint8_t>& out);

// Cache key for GPU-palette textures: masks out TCW palette-select bits so palette swaps share
// one index texture, and sets bit 6 so it never collides with RGBA cache keys.
inline std::uint64_t gpu_palette_cache_key(std::uint32_t tcw, std::uint32_t tsp,
                                           std::uint32_t stride) noexcept {
    const std::uint32_t masked_tcw = tcw & ~(0x3Fu << 21);
    return (static_cast<std::uint64_t>(masked_tcw) << 32) | (tsp & 63u) | 0x40u |
           (static_cast<std::uint64_t>(stride) << 7);
}

// Returns true when a 16-bit texture can be uploaded in its native packed format without
// expanding to RGBA8888 on the CPU.
inline bool is_native_16bit_eligible(const TextureInfo& info, bool has_transform) noexcept {
    return !has_transform && !info.vq && !info.mipmapped &&
           (info.format == PixelFormat::Argb1555 || info.format == PixelFormat::Rgb565 ||
            info.format == PixelFormat::Argb4444);
}

// Decodes a non-VQ, non-mipmapped Argb1555, Rgb565, or Argb4444 texture into packed 16-bit
// texels (row 0 at the top), matching B5G5R5A1 / B5G6R5 / B4G4R4A4 bit layout.
bool decode_texture_16bit(const TextureInfo& info, const std::uint8_t* vram,
                          std::size_t vram_size, std::vector<std::uint16_t>& out);

struct PaletteHashes {
    std::array<std::uint64_t, 64> bank16{};
    std::array<std::uint64_t, 4> bank256{};
};

void compute_palette_hashes(std::span<const std::uint32_t, 1024> palette,
                            PaletteHashes& out) noexcept;

std::uint64_t texture_index_hash(const TextureInfo& info, const std::uint8_t* vram,
                                 std::size_t vram_size) noexcept;

std::uint64_t texture_content_hash(const TextureInfo& info, const std::uint8_t* vram,
                                   std::size_t vram_size,
                                   const PaletteHashes& palette_hashes) noexcept;

std::uint64_t texture_content_hash(const TextureInfo& info, const std::uint8_t* vram,
                                   std::size_t vram_size, const std::uint32_t* palette) noexcept;

// Unpacks the 1024 words of palette memory into RGBA8888.
void unpack_palette(const std::uint32_t* palette_ram, PaletteFormat format, std::uint32_t* out);

// The twiddled (Morton) offset of a texel, in texels. Exposed for the tests.
std::uint32_t twiddle_index(std::uint32_t x, std::uint32_t y, std::uint32_t width,
                            std::uint32_t height);

}  // namespace dream::render
