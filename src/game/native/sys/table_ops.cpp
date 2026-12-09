#include <cstdint>

#include "dream/runtime/sh4/ops.h"

#include "game/native/native.h"

namespace dream::mslug6::native {
namespace {

constexpr std::uint32_t kObjTableBasePtr = 0x8c3656c0u;
constexpr std::uint32_t kObjTableCountAddr = 0x8c3656c4u;
constexpr std::uint32_t kAuxTableBasePtr = 0x8c3656c8u;
constexpr std::uint32_t kAuxTableCountAddr = 0x8c3656ccu;
constexpr std::uint32_t kObjTableErrorAddr = 0x8c3656e0u;
constexpr std::uint32_t kObjEntryStride = 24u;
constexpr std::uint32_t kAuxEntryStride = 40u;

constexpr std::uint32_t kSpriteMgrAddr = 0x8c25ea00u;
constexpr std::uint32_t kSpriteSlotStride = 24u;

}  // namespace

// 0x8c039f52: set SH-4 SR interrupt mask bits (bits 7..4) to (r4 & 0xF), returning the previous
// 4-bit mask in r0.
bool set_imask(dream::sh4::Ctx& c, dream::Memory&) noexcept {
    if (!is_enabled())
        return false;
    const std::uint32_t sr = dream::sh4::read_sr(c);
    const std::uint32_t prev = (sr >> 4) & 0xFu;
    dream::sh4::write_sr(c, (sr & ~0xF0u) | ((c.r[4] & 0xFu) << 4));
    c.r[0] = prev;
    c.cycles += 20u;
    return true;
}

// 0x8c01b904: 3-instruction getter `return *reinterpret_cast<uint32_t*>(r4)`.
bool deref_u32(dream::sh4::Ctx& c, dream::Memory& m) noexcept {
    if (!is_enabled())
        return false;
    c.r[0] = m.read32(c.r[4]);
    c.cycles += 2u;
    return true;
}

// 0x8c01d516: checks whether ((r4 & 0xFF00) >> 8) is in [5..8] or [19..22].
bool obj_mask_check(dream::sh4::Ctx& c, dream::Memory&) noexcept {
    if (!is_enabled())
        return false;
    const std::uint32_t hi = (c.r[4] >> 8) & 0xFFu;
    const bool match = (hi >= 5u && hi <= 8u) || (hi >= 19u && hi <= 22u);
    c.r[0] = match ? 1u : 0u;
    c.cycles += match ? 12u : 30u;
    return true;
}

// 0x8c01d5dc: linear search over the 24-byte object table for an entry whose *(entry+12) != 0
// and **(entry+12) == r4. Returns matching index in r0 or -1.
bool obj_table_find(dream::sh4::Ctx& c, dream::Memory& m) noexcept {
    if (!is_enabled())
        return false;
    const std::uint32_t key = c.r[4];
    const std::uint32_t base = m.read32(kObjTableBasePtr);
    const auto count = static_cast<std::int32_t>(m.read32(kObjTableCountAddr));
    for (std::int32_t i = 0; i < count; ++i) {
        const std::uint32_t entry = base + static_cast<std::uint32_t>(i) * kObjEntryStride;
        const std::uint32_t ptr = m.read32(entry + 12u);
        if (ptr != 0 && m.read32(ptr) == key) {
            c.r[0] = static_cast<std::uint32_t>(i);
            c.cycles += 10u + static_cast<std::uint32_t>(i + 1) * 16u;
            return true;
        }
    }
    c.r[0] = 0xFFFFFFFFu;
    c.cycles += 10u + static_cast<std::uint32_t>(count > 0 ? count : 0) * 16u;
    return true;
}

// 0x8c01d614: allocates the first free 24-byte object entry (where *(entry+12) == 0), writing
// its guest pointer to *r4. If r5 != 0, also allocates the first free 40-byte aux entry (where
// *aux == -1), writing its guest pointer to *r5. On failure sets *(0x8c3656e0) = 7 and returns
// -1; on success returns the object index in r0.
bool obj_table_alloc(dream::sh4::Ctx& c, dream::Memory& m) noexcept {
    if (!is_enabled())
        return false;
    const std::uint32_t out_entry = c.r[4];
    const std::uint32_t out_aux = c.r[5];
    m.write32(out_entry, 0u);

    const std::uint32_t base = m.read32(kObjTableBasePtr);
    const auto count = static_cast<std::int32_t>(m.read32(kObjTableCountAddr));
    std::int32_t found_idx = -1;
    for (std::int32_t i = 0; i < count; ++i) {
        const std::uint32_t entry = base + static_cast<std::uint32_t>(i) * kObjEntryStride;
        if (m.read32(entry + 12u) == 0u) {
            m.write32(out_entry, entry);
            found_idx = i;
            break;
        }
    }
    if (found_idx < 0) {
        m.write32(kObjTableErrorAddr, 7u);
        c.r[0] = 0xFFFFFFFFu;
        c.cycles += 20u + static_cast<std::uint32_t>(count > 0 ? count : 0) * 10u;
        return true;
    }

    if (out_aux != 0u) {
        m.write32(out_aux, 0u);
        const std::uint32_t aux_base = m.read32(kAuxTableBasePtr);
        const auto aux_count = static_cast<std::int32_t>(m.read32(kAuxTableCountAddr));
        bool aux_found = false;
        for (std::int32_t j = 0; j < aux_count; ++j) {
            const std::uint32_t aux = aux_base + static_cast<std::uint32_t>(j) * kAuxEntryStride;
            if (m.read32(aux) == 0xFFFFFFFFu) {
                m.write32(out_aux, aux);
                aux_found = true;
                break;
            }
        }
        if (!aux_found) {
            m.write32(kObjTableErrorAddr, 7u);
            c.r[0] = 0xFFFFFFFFu;
            c.cycles += 26u + static_cast<std::uint32_t>(found_idx + 1) * 10u +
                        static_cast<std::uint32_t>(aux_count > 0 ? aux_count : 0) * 10u;
            return true;
        }
    }

    c.r[0] = static_cast<std::uint32_t>(found_idx);
    c.cycles += 20u + static_cast<std::uint32_t>(found_idx + 1) * 10u;
    return true;
}

// 0x8c050364: scans the 24-byte slot array at *(0x8c25ea20) (length *(0x8c25ea08)) for the first
// slot with (flags & 1) == 0, marks it active (flags = 1), and returns its guest address in r0
// (or 0 if full).
bool sprite_slot_alloc(dream::sh4::Ctx& c, dream::Memory& m) noexcept {
    if (!is_enabled())
        return false;
    const std::uint32_t count = m.read32(kSpriteMgrAddr + 8u);
    const std::uint32_t array_base = m.read32(kSpriteMgrAddr + 32u);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t slot = array_base + i * kSpriteSlotStride;
        if ((m.read16(slot) & 1u) == 0u) {
            m.write16(slot, 1u);
            c.r[0] = slot;
            c.cycles += 19u + i * 16u;
            return true;
        }
    }
    c.r[0] = 0u;
    c.cycles += 10u + count * 16u;
    return true;
}

// 0x8c050430: doubly-linked list push_front(head_ptr=r4, tail_ptr=r5, node=r6).
// Node links: prev at @(4, node), next at @(8, node).
bool sprite_list_push_front(dream::sh4::Ctx& c, dream::Memory& m) noexcept {
    if (!is_enabled())
        return false;
    const std::uint32_t head_ptr = c.r[4];
    const std::uint32_t tail_ptr = c.r[5];
    const std::uint32_t node = c.r[6];
    const std::uint32_t head = m.read32(head_ptr);
    if (head == 0u) {
        m.write32(node + 4u, 0u);
        m.write32(node + 8u, 0u);
        m.write32(head_ptr, node);
        m.write32(tail_ptr, node);
        c.cycles += 11u;
    } else {
        const std::uint32_t prev = m.read32(head + 4u);
        m.write32(node + 4u, prev);
        m.write32(node + 8u, head);
        m.write32(head + 4u, node);
        m.write32(head_ptr, node);
        c.cycles += 13u;
    }
    return true;
}

}  // namespace dream::mslug6::native
