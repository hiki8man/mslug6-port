// Guest memory interface used by emitted code (docs/emitter-design.md).
//
// Emitted functions receive a Memory& and call these accessors with guest virtual addresses.
// The full Dreamcast map (RAM mirrors, VRAM views, MMIO dispatch, store queues) is WP2.1; the
// BareMemory implementation below is the harness's RAM-only substitute and traps on anything else.
#pragma once

#include <cstdint>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

#include "dream/runtime/mem/write_watch.h"

namespace dream {

class Memory {
public:
    virtual ~Memory() = default;

    // Inline fast path for main RAM (P1 0x8C..0x8F, P2 0xAC..0xAF, P0 0x0C..0x0F).
    // When fast_ram_read_ / fast_ram_write_ are set (and journaling / hash_writes are off),
    // guest RAM accesses compile down to a single load/store instruction with no virtual call.
    static constexpr bool is_fast_ram(std::uint32_t a) noexcept {
        return ((a & 0xDC000000u) == 0x8C000000u) || ((a & 0xFC000000u) == 0x0C000000u);
    }

    std::uint8_t read8(std::uint32_t addr) {
        if (fast_ram_read_ && is_fast_ram(addr))
            return fast_ram_read_[addr & 0x00FFFFFFu];
        return read8_slow(addr);
    }
    std::uint16_t read16(std::uint32_t addr) {
        if (fast_ram_read_ && is_fast_ram(addr) && (addr & 0x00FFFFFFu) <= 0x00FFFFFEu) {
            std::uint16_t v;
            std::memcpy(&v, fast_ram_read_ + (addr & 0x00FFFFFFu), 2);
            return v;
        }
        return read16_slow(addr);
    }
    std::uint32_t read32(std::uint32_t addr) {
        if (fast_ram_read_ && is_fast_ram(addr) && (addr & 0x00FFFFFFu) <= 0x00FFFFFCu) {
            std::uint32_t v;
            std::memcpy(&v, fast_ram_read_ + (addr & 0x00FFFFFFu), 4);
            return v;
        }
        return read32_slow(addr);
    }
    std::uint64_t read64(std::uint32_t addr) {
        if (fast_ram_read_ && is_fast_ram(addr) && (addr & 0x00FFFFFFu) <= 0x00FFFFF8u) {
            std::uint64_t v;
            std::memcpy(&v, fast_ram_read_ + (addr & 0x00FFFFFFu), 8);
            return v;
        }
        return read64_slow(addr);
    }
#ifdef DREAM_NETPLAY
    // Borrowed for one active History step. All main RAM mirrors share the flags.
    void set_history_ram_flags(const std::uint8_t* flags) noexcept { ram_flags_ = flags; }
#endif

private:
#ifdef DREAM_NETPLAY
    const std::uint8_t* ram_flags_ = nullptr;
#if defined(AW_TUNED_RAM_STORES)
#if UINTPTR_MAX == UINT32_MAX
    // x86: keep the address and value intact so the uncommon case can tail-call.
    // Only a straddling write can run past the end of a 16 MiB RAM mirror.
    template <class T>
    __declspec(noinline) void store_watched(std::uint32_t addr, T v) {
        const auto off = addr & 0x00FFFFFFu;
        if constexpr (sizeof(T) > 1) {
            if (off > 0x01000000u - sizeof(T)) {
                if constexpr (sizeof(T) == 2)
                    return write16_slow(addr, v);
                else if constexpr (sizeof(T) == 4)
                    return write32_slow(addr, v);
                else
                    return write64_slow(addr, v);
            }
        }
        mem::WriteWatch::before(mem::Bank::Ram, fast_ram_write_, off, sizeof(T));
        std::memcpy(fast_ram_write_ + off, &v, sizeof(T));
    }

    template <class T>
    __forceinline bool store_ram(std::uint32_t addr, T v) {
        if (!fast_ram_write_ || (unsigned(journaling) | unsigned(hash_writes)) ||
            !is_fast_ram(addr))
            return false;
        constexpr auto block = mem::WriteWatch::block;
        constexpr auto mask = 0x00FFFFFFu;
        static_assert(block == 256 && sizeof(T) <= block);
        if ((addr & (block - 1u)) > block - sizeof(T) || !ram_flags_ ||
            !ram_flags_[(addr & mask) / block])
            store_watched(addr, v);
        else
            std::memcpy(fast_ram_write_ + (addr & mask), &v, sizeof(T));
        return true;
    }

#else
    template <unsigned Width>
    __forceinline bool saved_ram(std::uint32_t off) const noexcept {
        constexpr auto block = mem::WriteWatch::block;
        const auto* flags = ram_flags_;
        if (!flags)
            return false;
        const auto first = off / block;
        // Both endpoints are in range. A scalar store touches at most two 256-byte blocks.
        static_assert(Width && Width <= block);
        if constexpr (Width == 1)
            return flags[first] != 0;
        else {
            const auto last = (off + Width - 1u) / block;
            return (flags[first] & flags[last]) != 0;
        }
    }
    __forceinline void record_store(std::uint32_t off, unsigned width) {
        // Single-block slow miss. Keep the same authoritative bitmap as DMA and SQ.
        // The generic tracker handles partial ranges and cross-block stores.
        constexpr auto block = mem::WriteWatch::block;
        auto* watch = mem::WriteWatch::current();
        if (!watch)
            return;
        const auto& ram = watch->ranges[static_cast<unsigned>(mem::Bank::Ram)];
        if (ram_flags_ && ram.base == fast_ram_write_ && ram.size == 0x01000000u &&
            off % block <= block - width) {
            const auto index = off / block;
            auto& word = ram.seen[index / 64];
            const auto bit = std::uint64_t{1} << (index % 64);
            if (!(word & bit)) {
                watch->capture(mem::Bank::Ram, index);
                word |= bit;
            }
            return;
        }
        mem::WriteWatch::before(mem::Bank::Ram, fast_ram_write_, off, width);
    }
    template <class T>
    __declspec(noinline) void store_watched(std::uint32_t off, T v) {
        record_store(off, sizeof(T));
        std::memcpy(fast_ram_write_ + off, &v, sizeof(T));
    }

    template <class T>
    __forceinline bool store_ram(std::uint32_t addr, T v) {
        auto* const ram = fast_ram_write_;
        const auto off = addr & 0x00ffffffu;
        const auto observe = static_cast<unsigned>(journaling) | static_cast<unsigned>(hash_writes);
        if (!ram || observe || !is_fast_ram(addr) || off > 0x01000000u - sizeof(T))
            return false;
        if (!saved_ram<sizeof(T)>(off))
            store_watched(off, v);
        else
            std::memcpy(ram + off, &v, sizeof(T));
        return true;
    }
#endif
#else
    __declspec(noinline) void remember_ram(std::uint32_t off, unsigned width) {
        mem::WriteWatch::before(mem::Bank::Ram, fast_ram_write_, off, width);
    }
    template <unsigned Width>
    __forceinline void before_ram(std::uint32_t addr) {
        constexpr auto block = mem::WriteWatch::block;
        const auto off = addr & 0x00FFFFFFu;
        // Even when the first block was saved, a straddling store can touch a new one.
        if (ram_flags_ && off % block <= block - Width && ram_flags_[off / block])
            return;
        remember_ram(off, Width);
    }
#endif
#else
    template <unsigned>
    static void before_ram(std::uint32_t) {}
#endif

public:
#if defined(DREAM_NETPLAY) && defined(AW_TUNED_RAM_STORES)
    void write8(std::uint32_t addr, std::uint8_t v) {
        if (!store_ram(addr, v))
            write8_slow(addr, v);
    }
    void write16(std::uint32_t addr, std::uint16_t v) {
        if (!store_ram(addr, v))
            write16_slow(addr, v);
    }
    void write32(std::uint32_t addr, std::uint32_t v) {
        if (!store_ram(addr, v))
            write32_slow(addr, v);
    }
    void write64(std::uint32_t addr, std::uint64_t v) {
        if (!store_ram(addr, v))
            write64_slow(addr, v);
    }
#else
    void write8(std::uint32_t addr, std::uint8_t v) {
        if (fast_ram_write_ && !journaling && !hash_writes && is_fast_ram(addr)) {
            before_ram<sizeof(v)>(addr);
            fast_ram_write_[addr & 0x00FFFFFFu] = v;
            return;
        }
        write8_slow(addr, v);
    }
    void write16(std::uint32_t addr, std::uint16_t v) {
        if (fast_ram_write_ && !journaling && !hash_writes && is_fast_ram(addr) &&
            (addr & 0x00FFFFFFu) <= 0x00FFFFFEu) {
            before_ram<sizeof(v)>(addr);
            std::memcpy(fast_ram_write_ + (addr & 0x00FFFFFFu), &v, 2);
            return;
        }
        write16_slow(addr, v);
    }
    void write32(std::uint32_t addr, std::uint32_t v) {
        if (fast_ram_write_ && !journaling && !hash_writes && is_fast_ram(addr) &&
            (addr & 0x00FFFFFFu) <= 0x00FFFFFCu) {
            before_ram<sizeof(v)>(addr);
            std::memcpy(fast_ram_write_ + (addr & 0x00FFFFFFu), &v, 4);
            return;
        }
        write32_slow(addr, v);
    }
    void write64(std::uint32_t addr, std::uint64_t v) {
        if (fast_ram_write_ && !journaling && !hash_writes && is_fast_ram(addr) &&
            (addr & 0x00FFFFFFu) <= 0x00FFFFF8u) {
            before_ram<sizeof(v)>(addr);
            std::memcpy(fast_ram_write_ + (addr & 0x00FFFFFFu), &v, 8);
            return;
        }
        write64_slow(addr, v);
    }
#endif
    // Store queue: writes to 0xE0000000..0xE3FFFFFF buffer inline in the SQ; PREF flushes 32 bytes.
    void sq_write32(std::uint32_t addr, std::uint32_t v) noexcept {
        sq_[(addr >> 5) & 1u][(addr >> 2) & 7u] = v;
    }
    virtual void sq_flush(std::uint32_t addr) = 0;

    void disable_fast_writes() noexcept { fast_ram_write_ = nullptr; }
    bool fast_writes_enabled() const noexcept { return fast_ram_write_ != nullptr; }

    // Only for straight-line translated groups. A pointer never survives a poll, label,
    // call, base-register change or any operation that could invoke a bus callback.
    template <unsigned Span, unsigned Alignment, bool Writes>
    std::uint8_t* ram_group(std::uint32_t addr) const noexcept {
        static_assert(Span > 0 && Span <= 64);
        static_assert(Alignment == 1 || Alignment == 2 || Alignment == 4);
        const auto off = addr & 0x00ffffffu;
        if (!fast_ram_read_ || journaling || hash_writes || !is_fast_ram(addr) ||
            (addr & (Alignment - 1)) || off > 0x01000000u - Span)
            return nullptr;
        if constexpr (Writes) {
            if (fast_ram_write_ != fast_ram_read_)
                return nullptr;
#ifdef DREAM_NETPLAY
            // A first write must still pass through the scalar store at its original
            // position. Never pre-save gaps or a subsequent block on the group's behalf.
            constexpr auto block = mem::WriteWatch::block;
            // No bitmap means no proof. Do not import the host's TLS into AOT code.
            if (!ram_flags_ || off % block > block - Span || !ram_flags_[off / block])
                return nullptr;
#endif
        }
        return fast_ram_read_ + off;
    }
    template <class T>
    static T group_read(const std::uint8_t* p) noexcept {
        T v;
        std::memcpy(&v, p, sizeof(v));
        return v;
    }
    template <class T>
    static void group_write(std::uint8_t* p, T v) noexcept {
        std::memcpy(p, &v, sizeof(v));
    }

    // Instruction fetches and translation signatures do not appear in an
    // AOT data trace. PC-relative literals may be folded into the code too.
    // Keep these distinct from ordinary data reads in developer replay only.
#ifdef DREAM_DEV_INTERPRETER
    virtual std::uint16_t code16(std::uint32_t a) { return read16(a); }
    virtual std::uint16_t literal16(std::uint32_t a) { return read16(a); }
    virtual std::uint32_t literal32(std::uint32_t a) { return read32(a); }
#else
    std::uint16_t code16(std::uint32_t a) { return read16(a); }
    std::uint16_t literal16(std::uint32_t a) { return read16(a); }
    std::uint32_t literal32(std::uint32_t a) { return read32(a); }
#endif

    // Checked inline by write* so differential hashing and replay journaling never miss a store.
    bool hash_writes = false;
    bool journaling = false;

    // Host-only diagnostics. Neither field is an input to guest execution.
    bool spin_skip = false;
    std::uint64_t skipped_rounds = 0;
    bool stable_poll_address(std::uint32_t addr, unsigned width) const noexcept {
        return fast_ram_read_ && is_fast_ram(addr) && !journaling &&
               (addr & 0xFFFFFFu) <= 0x1000000u - width;
    }
#ifdef DREAM_DEV_INTERPRETER
    struct ExecutionObserver {
        virtual void code(std::uint32_t pc, std::uint32_t end, bool interpreted) = 0;
        virtual void transfer(std::uint32_t from, std::uint32_t to, char kind) = 0;
    };
    ExecutionObserver* observer = nullptr;
#endif

protected:
    // SQ uses the same mirrors and per-step saved blocks as scalar RAM writes.
    // Only skip the tracker when the entire burst was already captured.
    void before_sq_ram(const std::uint8_t* base, std::uint32_t off) const {
#ifdef DREAM_NETPLAY
        constexpr auto block = mem::WriteWatch::block;
        if (ram_flags_ && off % block <= block - 32u && ram_flags_[off / block])
            return;
#endif
        mem::WriteWatch::before(mem::Bank::Ram, base, off, 32);
    }

    virtual std::uint8_t read8_slow(std::uint32_t addr) = 0;
    virtual std::uint16_t read16_slow(std::uint32_t addr) = 0;
    virtual std::uint32_t read32_slow(std::uint32_t addr) = 0;
    virtual std::uint64_t read64_slow(std::uint32_t addr) = 0;
    virtual void write8_slow(std::uint32_t addr, std::uint8_t v) = 0;
    virtual void write16_slow(std::uint32_t addr, std::uint16_t v) = 0;
    virtual void write32_slow(std::uint32_t addr, std::uint32_t v) = 0;
    virtual void write64_slow(std::uint32_t addr, std::uint64_t v) = 0;

    std::uint8_t* fast_ram_read_ = nullptr;
    std::uint8_t* fast_ram_write_ = nullptr;
    std::uint32_t sq_[2][8]{};
};

// 16 MB of main RAM at every alias of area 3 (0x0C000000 physical), nothing else. Accesses outside
// RAM throw, which is what the harness wants: a translated test program touching MMIO is a bug.
class BareMemory final : public Memory {
public:
    static constexpr std::uint32_t kRamSize = 16u * 1024 * 1024;

    BareMemory() : ram_(new std::uint8_t[kRamSize]()) {
        fast_ram_read_ = ram_.get();
        fast_ram_write_ = ram_.get();
    }

    std::uint8_t* ram() noexcept { return ram_.get(); }

    void sq_flush(std::uint32_t) override {}  // no QACR mapping in the bare harness

protected:
    std::uint8_t read8_slow(std::uint32_t a) override { return ram_[idx(a)]; }
    std::uint16_t read16_slow(std::uint32_t a) override {
        std::uint16_t v;
        std::memcpy(&v, ram_.get() + idx(a), 2);
        return v;
    }
    std::uint32_t read32_slow(std::uint32_t a) override {
        std::uint32_t v;
        std::memcpy(&v, ram_.get() + idx(a), 4);
        return v;
    }
    std::uint64_t read64_slow(std::uint32_t a) override {
        std::uint64_t v;
        std::memcpy(&v, ram_.get() + idx(a), 8);
        return v;
    }
    void write8_slow(std::uint32_t a, std::uint8_t v) override { ram_[idx(a)] = v; }
    void write16_slow(std::uint32_t a, std::uint16_t v) override {
        std::memcpy(ram_.get() + idx(a), &v, 2);
    }
    void write32_slow(std::uint32_t a, std::uint32_t v) override {
        std::memcpy(ram_.get() + idx(a), &v, 4);
    }
    void write64_slow(std::uint32_t a, std::uint64_t v) override {
        std::memcpy(ram_.get() + idx(a), &v, 8);
    }

private:
    std::uint32_t idx(std::uint32_t a) const {
        // Any P0/P1/P2/P3 alias of area 3 lands in RAM; RAM itself is mirrored across the 64 MB
        // area.
        if (((a & 0x1C000000u) != 0x0C000000u)) {
            char buf[64];
            std::snprintf(buf, sizeof buf, "BareMemory: access outside RAM at 0x%08x", a);
            throw std::out_of_range(buf);
        }
        return a & (kRamSize - 1);
    }

    std::unique_ptr<std::uint8_t[]> ram_;
};

}  // namespace dream
