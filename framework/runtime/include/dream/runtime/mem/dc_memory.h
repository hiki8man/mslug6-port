// The Dreamcast address space (WP2.1, docs/runtime-memory.md): main RAM with its mirrors, VRAM in
// both views, sound RAM, flash, boot ROM, on-chip RAM, the store queues with PREF flush through
// QACR, and an MMIO dispatch table the hardware cores of later work packages register into.
// Unhandled accesses go to a fault log instead of aborting, so a title keeps running while the
// log shows what it touched.
#pragma once

#include <array>
#include <atomic>
#include <bitset>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "dream/runtime/memory.h"

namespace dream {
class Checkpoint;
#ifdef DREAM_DEV_INTERPRETER
namespace devinterp {
class Replay;
}
#endif
}  // namespace dream

namespace dream::mem {

// A device on the bus. Sizes are 1, 2 or 4; 64-bit accesses arrive as two 32-bit ones.
class MmioHandler {
public:
    virtual ~MmioHandler() = default;
    virtual std::uint32_t read(std::uint32_t addr, unsigned size) = 0;
    virtual void write(std::uint32_t addr, std::uint32_t value, unsigned size) = 0;
    // A store-queue flush: 32 bytes as eight words. Default splits into word writes.
    virtual void write_burst(std::uint32_t addr, const std::uint32_t* words) {
        for (unsigned i = 0; i < 8; ++i) write(addr + 4 * i, words[i], 4);
    }
};

// A block of registers with no behaviour yet: reads return what was written. Used for on-chip
// modules a booting title programs but the runtime does not model (DMAC, BSC, UBC, CPG/WDT).
class RegisterFile final : public MmioHandler {
public:
    RegisterFile(std::uint32_t base, std::uint32_t words) : base_(base), regs_(words, 0) {}
    void capture(Checkpoint& slot);
    std::uint32_t read(std::uint32_t addr, unsigned size) override {
        const std::uint32_t i = (addr - base_) >> 2;
        if (i >= regs_.size())
            return 0;
        // The device is word storage, so a narrower access returns the lane it addresses; without
        // the shift a halfword read at +2 hands back the low half and a RAM-backed device (the
        // Atomiswave battery SRAM) reads back something it never wrote.
        if (size >= 4)
            return regs_[i];
        const unsigned shift = (addr & 3u) * 8;
        const std::uint32_t mask = (size == 1 ? 0xFFu : 0xFFFFu) << shift;
        return (regs_[i] & mask) >> shift;
    }
    void write(std::uint32_t addr, std::uint32_t value, unsigned size) override {
        const std::uint32_t i = (addr - base_) >> 2;
        if (i >= regs_.size())
            return;
        if (size == 4) {
            regs_[i] = value;
        } else {  // merge a byte or halfword into its word (little-endian)
            const unsigned shift = (addr & 3u) * 8;
            const std::uint32_t mask = (size == 1 ? 0xFFu : 0xFFFFu) << shift;
            regs_[i] = (regs_[i] & ~mask) | ((value << shift) & mask);
        }
    }
    std::uint32_t& word(std::uint32_t offset) { return regs_[offset >> 2]; }

private:
    std::uint32_t base_;
    std::vector<std::uint32_t> regs_;
};

// A region whose writes are dropped and whose reads return zero: the instruction and operand
// cache address and data arrays at 0xF0000000..0xF7FFFFFF, which cache-maintenance loops write
// and nothing needs to model.
class NullRegion final : public MmioHandler {
public:
    std::uint32_t read(std::uint32_t, unsigned) override { return 0; }
    void write(std::uint32_t, std::uint32_t, unsigned) override {}
};

// The SH-4 unified TLB as its memory-mapped arrays expose it (SH7750 hardware manual 3.7): the
// address array at 0xF6000000, data array 1 at 0xF7000000 and data array 2 at 0xF7800000, entry n
// at offset n << 8. Katana's Shinobi fills it through these arrays to map the store-queue area onto
// the TA FIFO and RAM. Only store-queue flushes translate through it (DcMemory::sq_flush); ASIDs
// are not compared, which is right for the shared entries that code writes.
class Utlb final : public MmioHandler {
public:
    std::uint32_t read(std::uint32_t addr, unsigned size) override;
    void write(std::uint32_t addr, std::uint32_t value, unsigned size) override;
    // The physical address a valid entry maps va to, or false when none does.
    bool translate(std::uint32_t va, std::uint32_t& pa) const noexcept;
    void invalidate() noexcept;  // MMUCR.TI
    void capture(Checkpoint& slot);
    // Address-array writes with the associative bit set, which compare instead of index. Not
    // modelled; counted so a title that relies on them shows up.
    std::uint64_t associative_writes = 0;

private:
    friend class DcMemory;
    bool translate_cached(std::uint32_t va, std::uint32_t& pa, unsigned& last_hit) const noexcept;
    static constexpr std::uint32_t kValid = 0x100u;  // shared by the address and data arrays
    std::uint32_t addr_[64]{}, data1_[64]{}, data2_[64]{};
};

struct FaultRecord {
    std::uint32_t addr;
    unsigned size;
    bool write;
    std::uint64_t count;
};

// Unique (address, size, direction) triples with counts; bounded so a runaway loop cannot eat
// memory. This is the runtime half of the unreached-address report (docs/emitter-design.md).
class FaultLog {
public:
    static constexpr std::size_t kMaxUnique = 4096;
    void record(std::uint32_t addr, unsigned size, bool write);
    std::uint64_t total() const noexcept { return total_; }
    std::vector<FaultRecord> records() const;  // sorted by address
    std::string format() const;
    void clear();

private:
    std::unordered_map<std::uint64_t, FaultRecord> map_;
    std::uint64_t total_ = 0, dropped_ = 0;
};

class DcMemory final : public ::dream::Memory {
public:
    static constexpr std::uint32_t kRamSize = 16u << 20;
    static constexpr std::uint32_t kVramSize = 8u << 20;
    static constexpr std::uint32_t kAramSize = 8u
                                               << 20;  // Naomi/Atomiswave AICA: 8 MB of wave memory
    static constexpr std::uint32_t kBiosSize = 2u << 20;
    static constexpr std::uint32_t kFlashSize = 128u << 10;
    static constexpr std::uint32_t kOcramSize = 8u << 10;

    DcMemory();
    void capture(Checkpoint& slot);

    std::uint8_t* ram() noexcept { return ram_.get(); }
    std::uint8_t* vram() noexcept { return vram_.get(); }
    std::uint8_t* aram() noexcept { return aram_.get(); }

    // Host-side invalidation belongs to this machine, outside its checkpoint image.
    // Writers bypassing the guest bus must report the physical byte range [begin, end).
    static constexpr unsigned kVramPage = 4096;
    using DirtyVramPages = std::bitset<kVramSize / kVramPage>;
    DirtyVramPages take_vram_pages() noexcept;
    void mark_vram_dirty_range(std::uint32_t begin, std::uint32_t end) noexcept;

#ifdef DREAM_NETPLAY
    // A wave page covers exactly one 64-bit word in the first-write bitmap.
    // Undo writes bypass the bus. Retain those separately until the next packet.
    static constexpr unsigned kAudioPage = WriteWatch::block * 64;
    using AudioPages = std::bitset<kAramSize / kAudioPage>;
    void invalidate_audio_pages() noexcept { pending_audio_.set(); }
    void invalidate_audio_page(unsigned offset) { pending_audio_.set(offset / kAudioPage); }
    AudioPages take_audio_pages() noexcept {
        auto* log = WriteWatch::current();
        constexpr auto bank = static_cast<unsigned>(Bank::Aram);
        if (log && log->ranges[bank].base == aram() && log->ranges[bank].size == kAramSize) {
            const auto* seen = log->ranges[bank].seen;
            for (unsigned i = 0; i < pending_audio_.size(); ++i)
                if (seen[i])
                    pending_audio_.set(i);
            log->audio_sampled = true;
        } else {
            // Attachment and synchronized loading can run without a write watch.
            invalidate_audio_pages();
        }
        const auto pages = pending_audio_;
        pending_audio_.reset();
        return pages;
    }

private:
    AudioPages pending_audio_{};

public:
#endif
    // Console images are allocated on demand. On Atomiswave the cabinet Flash and
    // SRAM are separate MMIO devices, so neither fallback is mapped by default.
    void use_atomiswave(std::function<void(std::uint8_t*)> format_flash);
    bool atomiswave() const noexcept { return bool(format_flash_); }
    bool has_bios() const noexcept { return (console_images_ & kConsoleBios) != 0; }
    bool has_flash() const noexcept { return (console_images_ & kConsoleFlash) != 0; }
    std::uint8_t* bios();
    std::uint8_t* flash();
    FaultLog& faults() noexcept { return faults_; }
    // Called before every device (MMIO) access: the runtime advances the virtual clock to the
    // guest's cycle count here, so a timer or drive status read sees the present rather than the
    // last interrupt poll (Katana's syTmrGetCount busy-waits on TMU0 between polls).
    std::function<void()> on_device_access;
    // Development write watch: stores that touch [watch_lo, watch_hi) call on_watch_write with
    // the guest address and value (the launcher's DREAM_WATCH_WRITE).
    std::uint32_t watch_lo = 1, watch_hi = 0;
    std::function<void(std::uint32_t addr, std::uint32_t value, unsigned size)> on_watch_write;

    // Development aid: a rolling hash of every guest store. Two runs of the same program that
    // agree on this did the same thing, whether one was translated and the other interpreted, so
    // comparing it frame by frame finds where a translated run first goes wrong
    // (docs/differential-harness.md). Off by default, and one predictable branch when on.
    // (`hash_writes` and `journaling` live on `dream::Memory` so inline RAM writes see them.)
    std::uint64_t write_hash = 0, writes_hashed = 0;
    // Once the hashes say which frame diverged, the individual writes in a window around it say
    // which one: [log_from, log_to) are reported with their index, so two runs can be diffed line
    // for line down to the store that differs.
    std::uint64_t log_from = ~0ull, log_to = 0;
    std::function<void(std::uint64_t index, std::uint32_t addr, std::uint64_t value, unsigned size)>
        on_hashed_write;
    // A stored pointer carries the segment the code was running in, and the same guest function
    // reached through P1 and through P2 pushes a different return address on real hardware. A
    // statically translated build cannot reproduce that, and it is not a bug: the runtime masks
    // the segment off every access anyway. Masking the top three bits of a 32-bit value removes
    // the whole class of false difference, at the cost of not seeing a difference that lives only
    // in those bits.
    bool hash_mask_segment = false;

    // A journal of guest stores that can be undone, so the same guest function can be run twice
    // from the same memory: once as translated code and once through the interpreter, and the two
    // compared (docs/differential-harness.md). Device writes cannot be undone and must not be
    // repeated, so one sets `journal_saw_device` and the comparison is abandoned for that call.
    struct WriteRecord {
        std::uint32_t addr;
        std::uint64_t old_value, new_value;
        unsigned size;
    };
    bool journal_saw_device = false;
    std::vector<WriteRecord> journal;
    // Puts back what the journalled stores overwrote, newest first, and clears the journal.
    void undo_journal();
    // Applies the journal again, oldest first, for putting a rolled-back run back as it was.
    void redo_journal();
    void note_write(std::uint32_t addr, std::uint64_t value, unsigned size) noexcept {
        constexpr std::uint64_t kPrime = 0x100000001B3ull;
        if (hash_mask_segment && size == 4)
            value &= 0x1FFFFFFFull;
        if (writes_hashed >= log_from && writes_hashed < log_to && on_hashed_write)
            on_hashed_write(writes_hashed, addr, value, size);
        write_hash = (write_hash ^ (addr & 0x1FFFFFFFu)) * kPrime;
        write_hash = (write_hash ^ value) * kPrime;
        write_hash = (write_hash ^ size) * kPrime;
        ++writes_hashed;
    }
    // True when either the hash or the watch is armed, so the cold paths can skip the per-word
    // loop entirely.
    bool tracing_writes() const noexcept {
        return hash_writes || (on_watch_write && watch_lo < watch_hi);
    }
    // Every path that writes guest RAM reports through here, not just DcMemory::store. The hash
    // and the watch were originally wired into the store path alone, which left store-queue
    // bursts invisible to both: a run could differ from another in 32 bytes at a time and the
    // write hash would call the two identical. Anything that memcpys into `t.bytes` must call
    // this (docs/write-coverage.md).
    void note_ram_write(std::uint32_t addr, std::uint64_t value, unsigned size) noexcept {
        if (hash_writes)
            note_write(addr, value, size);
        if ((addr & 0x1FFFFFFFu) >= watch_lo && (addr & 0x1FFFFFFFu) < watch_hi && on_watch_write)
            on_watch_write(addr, static_cast<std::uint32_t>(value), size);
    }

    // Development aid: an access to an address that is in no region at all, called before it is
    // recorded in the fault log. The *first* one is where a run started going wrong; every access
    // after it is the guest following whatever garbage the first one returned, so catching it here
    // rather than reading the fault log afterwards is the difference between seeing the cause and
    // seeing the millionth symptom.
    std::function<void(std::uint32_t addr, unsigned size, bool write)> on_unmapped;

    // Devices. Physical ranges are [lo, hi) within the 512 MB physical space (area 0 registers,
    // area 4 TA FIFO); P4 ranges are virtual addresses at 0xE4000000 and above (on-chip modules).
    void map_mmio(std::uint32_t phys_lo, std::uint32_t phys_hi, MmioHandler* h);
    void map_p4(std::uint32_t lo, std::uint32_t hi, MmioHandler* h);

    // CCN exception registers the interrupt model writes and handlers read back through memory:
    // TRA 0xFF000020, EXPEVT 0xFF000024, INTEVT 0xFF000028.
    std::uint32_t tra = 0, expevt = 0, intevt = 0;

    // Store-queue area control registers (CCN QACR0/1 at 0xFF000038/0xFF00003C); bits 4:2 select
    // the 64 MB area the flushed data lands in.
    void set_qacr(unsigned n, std::uint32_t v) noexcept { qacr_[n & 1] = v & 0x1Cu; }
    std::uint32_t qacr(unsigned n) const noexcept { return qacr_[n & 1]; }

    // With MMUCR.AT set, store-queue flushes go through the UTLB instead of QACR.
    Utlb& utlb() noexcept { return utlb_; }
    std::uint64_t sq_tlb_flushes = 0;  // bursts the UTLB translated
    std::uint64_t sq_tlb_misses = 0;   // bursts it did not map; QACR used instead

    // Check consecutive aligned PREF destinations without changing the saved UTLB hint,
    // counters or device state. Only main RAM is safe to batch across interrupt polls.
    // Optional physical RAM offsets for checking aliases before a batch. Only
    // consume the output on success. Does not modify the UTLB or flush an SQ.
    bool sq_maps_to_ram(std::uint32_t first, unsigned bursts,
                        std::span<std::uint32_t> offsets = {}) const noexcept;

    // Uninterrupted SDK submissions may defer a contiguous run of RAM stores.
    // Probe without touching saved state. Commit only after the consumer has
    // taken ownership of the complete run, including all retained SQ lanes.
    using StoreQueues = std::array<std::array<std::uint32_t, 8>, 2>;
    struct SqRun {
        std::uint32_t offset;
        unsigned hint, translated, missed;
    };
    bool probe_sq_run(std::uint32_t first, unsigned bursts, SqRun& run) const noexcept;
    StoreQueues store_queues() const noexcept {
        StoreQueues queues;
        std::memcpy(queues.data(), sq_, sizeof sq_);
        return queues;
    }
    void commit_sq_run(const SqRun& run, const StoreQueues& queues) noexcept;

    // Host-only opt-in for native strips. The caller has already ruled out interrupts
    // and devices. Prepare stages one packet in SQ0/1 and must not change the mapping.
    // A miss does not call prepare or modify either queue. Keep one PREF per packet:
    // the next input can alias this output and untouched lanes persist in each SQ.
    static void set_sq_run_enabled(bool enabled) noexcept;
    // Only for a preflighted SDK strip with no events or guest-visible reads
    // of SQ between vertices. Generate each packet directly in RAM. Retain
    // untouched lanes from the correct queue and publish both final SQs.
    template <unsigned Fields, bool PairStores, class Prepare>
    bool try_vertex_run(std::uint32_t first, unsigned count, Prepare prepare) noexcept {
        static_assert(Fields == 4 || Fields == 6 || Fields == 7);
        auto* out = begin_vertex_run(first, count);
        if (!out)
            return false;
        for (unsigned i = 0; i < count; ++i, out += 32) {
            const auto* v = reinterpret_cast<const std::uint8_t*>(prepare(i));
            auto* sq = sq_[((first >> 5) + i) & 1u];
            if constexpr (Fields == 4) {
                std::memcpy(out, v, 16);
                std::memcpy(out + 16, sq + 4, 8);
                std::memcpy(out + 24, v + 16, 4);
            } else {
                std::memcpy(out, v, PairStores || Fields == 7 ? 32 : 28);
            }
            if constexpr (Fields == 4 || (Fields == 6 && !PairStores))
                std::memcpy(out + 28,
                            PairStores ? v + 28 : reinterpret_cast<const std::uint8_t*>(sq + 7), 4);
            if (i + 2 >= count)
                std::memcpy(sq, out, 32);
        }
        return true;
    }
    template <class Prepare>
    bool try_sq_ram_run(std::uint32_t first, unsigned bursts, Prepare prepare) noexcept {
        if (!sq_run_enabled_.load(std::memory_order_relaxed))
            return false;
        const auto offset = sq_run_offset(first, bursts);
        if (offset == kRamSize)
            return false;
        const bool translated = (ccn_[4] & 1u) != 0;
        for (unsigned i = 0; i < bursts; ++i) {
            prepare(i);
            if (translated)
                ++sq_tlb_flushes;
            const auto pos = offset + i * 32;
            WriteWatch::before(Bank::Ram, ram_.get(), pos, 32);
            std::memcpy(ram_.get() + pos, sq_[((first >> 5) + i) & 1u], 32);
        }
        return true;
    }

    // Memory interface (slow paths; RAM reads/writes and sq_write32 are inlined on Memory)
    void sq_flush(std::uint32_t a) override;

protected:
    std::uint8_t read8_slow(std::uint32_t a) override;
    std::uint16_t read16_slow(std::uint32_t a) override;
    std::uint32_t read32_slow(std::uint32_t a) override;
    std::uint64_t read64_slow(std::uint32_t a) override;
    void write8_slow(std::uint32_t a, std::uint8_t v) override;
    void write16_slow(std::uint32_t a, std::uint16_t v) override;
    void write32_slow(std::uint32_t a, std::uint32_t v) override;
    void write64_slow(std::uint32_t a, std::uint64_t v) override;

public:
    // The 32-bit VRAM view interleaves the two 4 MB banks word by word onto the 64-bit view.
    static std::uint32_t vram_map32(std::uint32_t offset32) noexcept;

private:
#ifdef DREAM_DEV_INTERPRETER
    // Installed only during the live pass of a developer comparison. Replay uses
    // its own Memory and never calls this bus a second time.
    friend class ::dream::devinterp::Replay;
    devinterp::Replay* recording_ = nullptr;
    std::uint16_t code16(std::uint32_t a) override;
#endif
    static std::atomic<bool> sq_run_enabled_;
    std::uint32_t sq_run_offset(std::uint32_t first, unsigned bursts,
                                bool native = false) const noexcept;
    std::uint8_t* begin_vertex_run(std::uint32_t first, unsigned count) noexcept;

    struct Target {
        enum Kind { kNone, kBytes, kMmio } kind = kNone;
        std::uint8_t* bytes = nullptr;  // kBytes: host pointer to the first byte
        MmioHandler* mmio = nullptr;    // kMmio
        std::uint32_t mmio_addr = 0;    // address handed to the handler
    };
    Target resolve(std::uint32_t a, unsigned size, bool write);
    template <typename T>
    T load(std::uint32_t a);
    template <typename T>
    void store(std::uint32_t a, T v);

    struct Range {
        std::uint32_t lo, hi;
        MmioHandler* h;
    };
    MmioHandler* find(const std::vector<Range>& t, std::uint32_t a) const noexcept;

    std::unique_ptr<std::uint8_t[]> ram_, vram_, aram_, bios_, flash_, ocram_;
    std::function<void(std::uint8_t*)> format_flash_;
    bool unexpected_console_write_ = false;
    static constexpr std::uint8_t kConsoleBios = 1, kConsoleFlash = 2;
    std::uint8_t console_images_ = 0;
    void capture_console(Checkpoint& slot);
    std::vector<Range> phys_mmio_, p4_mmio_;
    std::uint32_t qacr_[2]{};
    std::uint32_t ccn_[16]{};  // PTEH..QACR1 word registers at 0xFF000000 + 4n (CCR, TRA, EXPEVT,
                               // INTEVT, QACR aliased)
    Utlb utlb_;
    FaultLog faults_;
    DirtyVramPages pending_vram_{};
};

}  // namespace dream::mem
