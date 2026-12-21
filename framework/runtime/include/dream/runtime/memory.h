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
#else
    template <unsigned>
    static void before_ram(std::uint32_t) {}
#endif

public:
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
    // Store queue: writes to 0xE0000000..0xE3FFFFFF buffer inline in the SQ; PREF flushes 32 bytes.
    void sq_write32(std::uint32_t addr, std::uint32_t v) noexcept {
        sq_[(addr >> 5) & 1u][(addr >> 2) & 7u] = v;
    }
    virtual void sq_flush(std::uint32_t addr) = 0;

    void disable_fast_writes() noexcept { fast_ram_write_ = nullptr; }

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
