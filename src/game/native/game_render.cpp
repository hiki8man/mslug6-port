#include <array>
#include <cstdint>

#include "dream/runtime/sh4/ops.h"

#include "game/native/native.h"

namespace dream::mslug6::native {
namespace {

constexpr std::uint32_t kSpriteTableAddr = 0x8c3869d8u;
constexpr std::uint32_t kSpriteStride = 104u;
constexpr std::uint32_t kSpriteListA = 0x8c3ba9d8u;
constexpr std::uint32_t kSpriteCountAddr = 0x8c3bb9deu;
constexpr std::uint32_t kSpriteListB = 0x8c3bb9e0u;

constexpr std::uint32_t kMapObjTableAddr = 0x8c408658u;
constexpr std::uint32_t kMapObjStride = 16u;
constexpr std::int32_t kMapObjMaxEntries = 72;
constexpr std::uint32_t kMapInnerCountAddr = 0x8c408ad8u;
constexpr std::uint32_t kMapStepScaleAddr = 0x8c408adcu;
constexpr std::uint32_t kMapFloatConstAddr = 0x8c0cdd2cu;
constexpr std::uint32_t kMapCamXAddr = 0x8c406988u;
constexpr std::uint32_t kMapCamYAddr = 0x8c40698cu;
constexpr std::uint32_t kMapBiasXTable = 0x8c4069acu;
constexpr std::uint32_t kMapBiasYTable = 0x8c4069b8u;
constexpr std::uint32_t kMapHitCountAddr = 0x8c406d18u;
constexpr std::uint32_t kMapHitTagTable = 0x8c406d1cu;
constexpr std::uint32_t kMapHitIdxTable = 0x8c406e3cu;

}  // namespace

// 0x8c05e6ce: 2-pass 8-bit stable LSD radix sort of the sprite draw-order index list at
// 0x8c3ba9d8 (length uint16_t at 0x8c3bb9de), sorting by each 104-byte sprite's uint16_t key at
// 0x8c3869d8 + idx * 104. Uses 0x8c3bb9e0 as the intermediate buffer, matching guest RAM writes.
bool sprite_radix_sort(dream::sh4::Ctx& c, dream::Memory& m) noexcept {
    if (!is_enabled())
        return false;
    const std::uint16_t count = m.read16(kSpriteCountAddr);
    if (count == 0u) {
        c.cycles += 10u;
        return true;
    }

    std::array<std::uint16_t, 256> hist_lo{};
    std::array<std::uint16_t, 256> hist_hi{};

    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint16_t idx = m.read16(kSpriteListA + (i << 1));
        const std::uint16_t key =
            m.read16(kSpriteTableAddr + static_cast<std::uint32_t>(idx) * kSpriteStride);
        ++hist_lo[key & 0xFFu];
        ++hist_hi[(key >> 8) & 0xFFu];
    }

    for (std::size_t b = 1; b < 256; ++b) {
        hist_lo[b] = static_cast<std::uint16_t>(hist_lo[b] + hist_lo[b - 1]);
        hist_hi[b] = static_cast<std::uint16_t>(hist_hi[b] + hist_hi[b - 1]);
    }

    // Pass 1: stable scatter by low byte into kSpriteListB
    for (std::int32_t i = static_cast<std::int32_t>(count) - 1; i >= 0; --i) {
        const std::uint16_t idx = m.read16(kSpriteListA + (static_cast<std::uint32_t>(i) << 1));
        const std::uint16_t key =
            m.read16(kSpriteTableAddr + static_cast<std::uint32_t>(idx) * kSpriteStride);
        const std::uint16_t pos = --hist_lo[key & 0xFFu];
        m.write16(kSpriteListB + (static_cast<std::uint32_t>(pos) << 1), idx);
    }

    // Pass 2: stable scatter by high byte back into kSpriteListA
    for (std::int32_t i = static_cast<std::int32_t>(count) - 1; i >= 0; --i) {
        const std::uint16_t idx = m.read16(kSpriteListB + (static_cast<std::uint32_t>(i) << 1));
        const std::uint16_t key =
            m.read16(kSpriteTableAddr + static_cast<std::uint32_t>(idx) * kSpriteStride);
        const std::uint16_t pos = --hist_hi[(key >> 8) & 0xFFu];
        m.write16(kSpriteListA + (static_cast<std::uint32_t>(pos) << 1), idx);
    }

    // Approximate cycle count (avoiding the original's unoptimized 2048-bucket overhead while
    // keeping guest timing reasonable).
    c.cycles += 200u + static_cast<std::uint32_t>(count) * 120u;
    return true;
}

// 0x8c0cdc8c: scans the 72-entry map object table at 0x8c408658 for entries on `layer` (r4)
// matching screen-space coordinates (target_x=r7, target_y=*r15). On match writes -1 to *r6 and
// records the first hit into the hit log at 0x8c406d18/1c/3c.
bool map_obj_hit_check(dream::sh4::Ctx& c, dream::Memory& m) noexcept {
    if (!is_enabled())
        return false;
    if ((c.fpscr & (dream::sh4::FPSCR_PR | dream::sh4::FPSCR_SZ)) != 0u)
        return false;

    const std::uint32_t layer = c.r[4];
    const std::uint32_t tag = c.r[5];
    const std::uint32_t out_flag_ptr = c.r[6];
    const std::uint32_t target_x = c.r[7];
    const std::uint32_t target_y = m.read32(c.r[15]);

    const float scale_k = dream::sh4::u2f(m.read32(kMapFloatConstAddr));
    const float step_f = static_cast<float>(static_cast<std::int32_t>(m.read32(kMapStepScaleAddr)));
    const std::int32_t inner_count = static_cast<std::int32_t>(m.read32(kMapInnerCountAddr));
    const std::uint32_t cam_x = m.read32(kMapCamXAddr);
    const std::uint32_t cam_y = m.read32(kMapCamYAddr);
    const float bias_x = dream::sh4::u2f(m.read32(kMapBiasXTable + (layer << 2)));
    const float bias_y = dream::sh4::u2f(m.read32(kMapBiasYTable + (layer << 2)));

    std::uint32_t cycles = 20u;
    for (std::int32_t idx = 0; idx < kMapObjMaxEntries; ++idx) {
        const std::uint32_t ent =
            kMapObjTableAddr + static_cast<std::uint32_t>(idx) * kMapObjStride;
        const std::uint32_t state = m.read32(ent);
        cycles += 14u;
        if (state == 0xFFFFFFFEu)
            continue;
        if (state == 0xFFFFFFFFu)
            break;
        if (m.read32(ent + 12u) != layer)
            continue;

        const std::uint32_t ent_x = m.read32(ent + 4u);
        const std::uint32_t ent_y = m.read32(ent + 8u);
        for (std::int32_t k = 0; k < inner_count; ++k) {
            cycles += 44u;
            const std::uint32_t dx_off = dream::sh4::ftrc(step_f * static_cast<float>(k) * scale_k);
            const std::uint32_t sx = dream::sh4::ftrc(
                (static_cast<float>(static_cast<std::int32_t>(ent_x + dx_off - cam_x)) - bias_x) *
                2.0f);
            if (sx != target_x)
                continue;
            const std::uint32_t sy = dream::sh4::ftrc(
                (static_cast<float>(static_cast<std::int32_t>((0u - ent_y) - cam_y)) - bias_y) *
                2.0f);
            if (sy != target_y)
                continue;

            m.write32(out_flag_ptr, 0xFFFFFFFFu);
            if (m.read32(ent) != 0u) {
                const auto hc = static_cast<std::int32_t>(m.read32(kMapHitCountAddr));
                if (hc < kMapObjMaxEntries) {
                    m.write32(ent, 0u);
                    m.write32(kMapHitTagTable + (static_cast<std::uint32_t>(hc) << 2), tag);
                    m.write32(kMapHitCountAddr, static_cast<std::uint32_t>(hc + 1));
                    m.write32(kMapHitIdxTable + (static_cast<std::uint32_t>(hc) << 2),
                              static_cast<std::uint32_t>(idx));
                }
            }
        }
    }
    c.cycles += cycles;
    return true;
}

}  // namespace dream::mslug6::native
