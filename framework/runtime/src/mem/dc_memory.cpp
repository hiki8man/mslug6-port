#include "dream/runtime/mem/dc_memory.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <type_traits>

#include "dream/runtime/checkpoint.h"
#ifdef DREAM_DEV_INTERPRETER
#include "dream/runtime/devinterp/replay.h"
#endif
#include "dream/runtime/pvr/core.h"
#include "dream/runtime/pvr/draw_trace.h"
#if defined(_M_X64) || defined(__x86_64__)
#include "dream/runtime/pvr/host_draw.h"
#endif
#include "dream/runtime/sh4/sq_loop.h"

namespace dream::mem {

namespace {
unsigned g_utlb_last_hit = 0;
}  // namespace

DcMemory::DirtyVramPages DcMemory::take_vram_pages() noexcept {
    const auto pages = pending_vram_;
    pending_vram_.reset();
    return pages;
}

void DcMemory::mark_vram_dirty_range(std::uint32_t begin, std::uint32_t end) noexcept {
    const auto limit = std::min(end, kVramSize);
    if (begin >= limit)
        return;
    for (auto i = begin / kVramPage; i <= (limit - 1) / kVramPage; ++i) pending_vram_[i] = true;
}

void RegisterFile::capture(Checkpoint& slot) {
    slot.bytes(regs_.data(), regs_.size() * sizeof(regs_[0]));
}

void Utlb::capture(Checkpoint& slot) {
    slot.bytes(addr_, sizeof addr_);
    slot.bytes(data1_, sizeof data1_);
    slot.bytes(data2_, sizeof data2_);
    const auto hit = slot.value(g_utlb_last_hit);
    slot.require(hit < 64);
    slot.remember(g_utlb_last_hit, hit);
}

void DcMemory::capture_console(Checkpoint& slot) {
    if (!atomiswave()) {
        slot.bytes(bios(), kBiosSize);
        slot.bytes(flash(), kFlashSize);
        return;
    }

    const bool full = slot.scope() == Checkpoint::Scope::Full;
    std::uint8_t active = kConsoleBios | kConsoleFlash;
    if (!full) {
        // No exception across the guest stack. Fail at the next history boundary
        // if a title tried to store into a missing console image.
        if (unexpected_console_write_)
            throw std::runtime_error("unexpected write to an unmapped console image on Atomiswave");
        // A first FLASHROM call may materialize the console flash during play.
        // Rewinding past it must hide the bank again, even on repeated restores.
        active = slot.value(console_images_);
        slot.require((active & ~(kConsoleBios | kConsoleFlash)) == 0);
        slot.on_restore([this, active] { console_images_ &= active; });
    }

    // Full disk slots keep the exact legacy layout. Missing banks are generated
    // only in the output image. A non-default legacy field enables its backing
    // on restore, with any existing pointers kept stable.
    if (active & kConsoleBios) {
        slot.generated_bytes(
            kBiosSize,
            [this](std::uint8_t* dst) {
                if (has_bios())
                    std::memcpy(dst, bios_.get(), kBiosSize);
            },
            [this, full](const std::uint8_t* src) {
                if (!full || has_bios() ||
                    std::any_of(src, src + kBiosSize, [](auto b) { return b != 0; }))
                    std::memcpy(bios(), src, kBiosSize);
            });
    }
    if (active & kConsoleFlash) {
        slot.generated_bytes(
            kFlashSize,
            [this](std::uint8_t* dst) {
                if (has_flash())
                    std::memcpy(dst, flash_.get(), kFlashSize);
                else
                    format_flash_(dst);
            },
            [this, full](const std::uint8_t* src) {
                if (full && !has_flash()) {
                    auto blank = std::make_unique<std::uint8_t[]>(kFlashSize);
                    format_flash_(blank.get());
                    if (std::memcmp(blank.get(), src, kFlashSize) == 0)
                        return;
                }
                std::memcpy(flash(), src, kFlashSize);
            });
    }
}

void DcMemory::capture(Checkpoint& slot) {
    // Restore in place. The SH-4 fast path, sound chips and BIOS hold addresses in these banks.
    if (slot.scope() == Checkpoint::Scope::Full) {
        slot.bytes(ram_.get(), kRamSize);
        slot.bytes(vram_.get(), kVramSize);
        slot.bytes(aram_.get(), kAramSize);
        // A device-only restore never copies VRAM. History marks the ranges it undoes.
        slot.on_restore([this] { pending_vram_.set(); });
#ifdef DREAM_NETPLAY
        slot.on_restore([this] { invalidate_audio_pages(); });
#endif
    }
    capture_console(slot);
    slot.bytes(ocram_.get(), kOcramSize);
    slot.bytes(sq_, sizeof sq_);
    slot.bytes(qacr_, sizeof qacr_);
    slot.bytes(ccn_, sizeof ccn_);
    slot.keep(tra, expevt, intevt);
    utlb_.capture(slot);
}

// ---- FaultLog ----------------------------------------------------------------------------------

void FaultLog::record(std::uint32_t addr, unsigned size, bool write) {
    ++total_;
    const std::uint64_t key =
        (static_cast<std::uint64_t>(addr) << 8) | (size << 1) | (write ? 1u : 0u);
    auto it = map_.find(key);
    if (it != map_.end()) {
        ++it->second.count;
        return;
    }
    if (map_.size() >= kMaxUnique) {
        ++dropped_;
        return;
    }
    map_.emplace(key, FaultRecord{addr, size, write, 1});
}

std::vector<FaultRecord> FaultLog::records() const {
    std::vector<FaultRecord> out;
    out.reserve(map_.size());
    for (const auto& [k, r] : map_) out.push_back(r);
    std::sort(out.begin(), out.end(), [](const FaultRecord& a, const FaultRecord& b) {
        return a.addr != b.addr ? a.addr < b.addr : a.write < b.write;
    });
    return out;
}

std::string FaultLog::format() const {
    std::string s;
    char buf[96];
    for (const auto& r : records()) {
        std::snprintf(buf, sizeof buf, "0x%08x %s%u x%llu\n", r.addr, r.write ? "w" : "r", r.size,
                      static_cast<unsigned long long>(r.count));
        s += buf;
    }
    if (dropped_) {
        std::snprintf(buf, sizeof buf, "(%llu more unique faults not recorded)\n",
                      static_cast<unsigned long long>(dropped_));
        s += buf;
    }
    return s;
}

void FaultLog::clear() {
    map_.clear();
    total_ = dropped_ = 0;
}

// ---- Utlb --------------------------------------------------------------------------------------

std::uint32_t Utlb::read(std::uint32_t addr, unsigned) {
    const unsigned i = (addr >> 8) & 63;
    if (addr < 0xF7000000u)
        return addr_[i];
    return (addr & 0x00800000u) ? data2_[i] : data1_[i];
}

void Utlb::write(std::uint32_t addr, std::uint32_t value, unsigned size) {
    if (size != 4)
        return;
    const unsigned i = (addr >> 8) & 63;
    if (addr < 0xF7000000u) {
        if (addr & 0x80u) {
            ++associative_writes;
            return;
        }
        addr_[i] = value;  // VPN, D, V, ASID
        data1_[i] = (data1_[i] & ~kValid) | (value & kValid);
        return;
    }
    if (addr & 0x00800000u) {
        data2_[i] = value & 0xFu;  // TC, SA
        return;
    }
    data1_[i] = value & 0x1FFFFDFFu;  // PPN, V, SZ1, PR, SZ0, C, D, SH, WT
    addr_[i] = (addr_[i] & ~kValid) | (value & kValid);
}

bool Utlb::translate(std::uint32_t va, std::uint32_t& pa) const noexcept {
    return translate_cached(va, pa, g_utlb_last_hit);
}

bool Utlb::translate_cached(std::uint32_t va, std::uint32_t& pa,
                            unsigned& last_hit) const noexcept {
    static constexpr std::uint32_t kPageMask[4] = {0xFFFFFC00u, 0xFFFFF000u, 0xFFFF0000u,
                                                   0xFFF00000u};  // 1 KB, 4 KB, 64 KB, 1 MB
    // Consecutive store-queue bursts almost always stay within the same 64 KB / 1 MB UTLB page.
    {
        const std::uint32_t d = data1_[last_hit];
        if (d & kValid) {
            const std::uint32_t mask = kPageMask[((d >> 6) & 2u) | ((d >> 4) & 1u)];
            if (((va ^ addr_[last_hit]) & mask) == 0) {
                pa = (d & 0x1FFFFC00u & mask) | (va & ~mask);
                return true;
            }
        }
    }
    for (unsigned i = 0; i < 64; ++i) {
        if (!(data1_[i] & kValid))
            continue;
        const std::uint32_t mask = kPageMask[((data1_[i] >> 6) & 2u) | ((data1_[i] >> 4) & 1u)];
        if (((va ^ addr_[i]) & mask) == 0) {
            last_hit = i;
            pa = (data1_[i] & 0x1FFFFC00u & mask) | (va & ~mask);
            return true;
        }
    }
    return false;
}

void Utlb::invalidate() noexcept {
    for (unsigned i = 0; i < 64; ++i) {
        addr_[i] &= ~kValid;
        data1_[i] &= ~kValid;
    }
}

// ---- DcMemory ----------------------------------------------------------------------------------

DcMemory::DcMemory()
    : ram_(new std::uint8_t[kRamSize]()),
      vram_(new std::uint8_t[kVramSize]()),
      aram_(new std::uint8_t[kAramSize]()),
      ocram_(new std::uint8_t[kOcramSize]()) {
    const char* watch = std::getenv("DREAM_MEM_WATCH");
    if (!watch || !*watch) {
        fast_ram_read_ = ram_.get();
        fast_ram_write_ = ram_.get();
    }
}

void DcMemory::use_atomiswave(std::function<void(std::uint8_t*)> format_flash) {
    format_flash_ = std::move(format_flash);
}

std::uint8_t* DcMemory::bios() {
    if (!has_bios()) {
        if (!bios_)
            bios_ = std::make_unique<std::uint8_t[]>(kBiosSize);
        else
            std::memset(bios_.get(), 0, kBiosSize);
        console_images_ |= kConsoleBios;
    }
    return bios_.get();
}

std::uint8_t* DcMemory::flash() {
    if (!has_flash()) {
        if (!flash_)
            flash_ = std::make_unique<std::uint8_t[]>(kFlashSize);
        if (atomiswave())
            format_flash_(flash_.get());
        console_images_ |= kConsoleFlash;
    }
    return flash_.get();
}

void DcMemory::map_mmio(std::uint32_t lo, std::uint32_t hi, MmioHandler* h) {
    phys_mmio_.push_back({lo, hi, h});
}

void DcMemory::map_p4(std::uint32_t lo, std::uint32_t hi, MmioHandler* h) {
    p4_mmio_.push_back({lo, hi, h});
}

MmioHandler* DcMemory::find(const std::vector<Range>& t, std::uint32_t a) const noexcept {
    for (const auto& r : t)
        if (a >= r.lo && a < r.hi)
            return r.h;
    return nullptr;
}

// Same interleave as the hardware's 64-bit bus and Flycast's pvr_map32 (GPL-2.0, ADR 1): bank 0
// words go to even 64-bit slots, bank 1 words to odd ones.
std::uint32_t DcMemory::vram_map32(std::uint32_t offset32) noexcept {
    constexpr std::uint32_t kBankBit = 0x400000u;
    constexpr std::uint32_t kStaticBits = (kVramSize - 1) - (kBankBit * 2 - 1) + 3;
    constexpr std::uint32_t kOffsetBits = (kBankBit - 1) & ~3u;
    const std::uint32_t bank = (offset32 & kBankBit) / kBankBit;
    std::uint32_t rv = offset32 & kStaticBits;
    rv |= (offset32 & kOffsetBits) * 2;
    rv |= bank * 4;
    return rv;
}

DcMemory::Target DcMemory::resolve(std::uint32_t a, unsigned size, bool write) {
    Target t;
    // P4: store queues, the UTLB arrays, then the on-chip module registers.
    if ((a & 0xE0000000u) == 0xE0000000u) {
        if (a < 0xE4000000u) {
            t.kind = Target::kBytes;
            t.bytes = reinterpret_cast<std::uint8_t*>(&sq_[(a >> 5) & 1][0]) + (a & 0x1Cu);
            return t;
        }
        MmioHandler* h = (a >= 0xF6000000u && a < 0xF8000000u) ? &utlb_ : find(p4_mmio_, a);
        if (h) {
            t.kind = Target::kMmio;
            if (on_device_access)
                on_device_access();
            t.mmio = h;
            t.mmio_addr = a;
            return t;
        }
        if (on_unmapped)
            on_unmapped(a, size, write);
        faults_.record(a, size, write);
        return t;
    }
    // Operand cache as RAM (CCR.ORA): 8 KB in two 4 KB halves selected by bit 13, mirrored over
    // 0x7C000000-0x7FFFFFFF (SH7750 hardware manual, cache chapter).
    if ((a & 0xFC000000u) == 0x7C000000u) {
        t.kind = Target::kBytes;
        t.bytes = ocram_.get() + (((a >> 13) & 1u) << 12) + (a & 0xFFFu);
        return t;
    }
    const std::uint32_t phys = a & 0x1FFFFFFFu;
    switch (phys >> 26) {
        case 0: {  // area 0: ROM, flash, registers, sound RAM
            const std::uint32_t off = phys & 0x03FFFFFFu;
            // A device mapped over the boot ROM / console flash window takes precedence over the
            // plain bytes. Cart titles keep their BIOS flash and their battery-backed SRAM there
            // (0x00000000 flash, 0x00200000 SRAM), and this is the only way those devices see the
            // accesses -- the SRAM in particular used to read back as 0xFF from the console-flash
            // mirror, which the title then loaded as a task context.
            if (off < 0x00400000u && !phys_mmio_.empty()) {
                if (MmioHandler* h = find(phys_mmio_, phys)) {
                    t.kind = Target::kMmio;
                    if (on_device_access)
                        on_device_access();
                    t.mmio = h;
                    t.mmio_addr = phys;
                    return t;
                }
            }
            if (off < 0x00400000u && atomiswave() &&
                !(off < kBiosSize ? has_bios() : has_flash())) {
                unexpected_console_write_ |= write;
                break;  // go through the ordinary unmapped access log
            }
            if (off < 0x00200000u) {
                t.kind = Target::kBytes;
                t.bytes = bios() + off;
                return t;
            }
            if (off < 0x00400000u) {
                t.kind = Target::kBytes;
                t.bytes = flash() + (off & (kFlashSize - 1));
                return t;
            }
            if (off >= 0x00800000u && off < 0x01000000u) {
                t.kind = Target::kBytes;
                t.bytes = aram_.get() + (off & (kAramSize - 1));
                if (write)
                    WriteWatch::before(Bank::Aram, aram_.get(), (off & (kAramSize - 1)), size);
                return t;
            }
            break;  // registers: table below
        }
        case 1: {  // area 1: VRAM, 64-bit view at +0x0000000, 32-bit view at +0x1000000, mirrors
            const std::uint32_t off = phys & 0x007FFFFFu;
            const std::uint32_t voff = (phys & 0x01000000u) ? vram_map32(off) : off;
            t.kind = Target::kBytes;
            t.bytes = vram_.get() + voff;
            if (write) {
                mark_vram_dirty_range(voff, voff + size);
                WriteWatch::before(Bank::Vram, vram_.get(), voff, size);
#ifdef DREAM_NETPLAY
                // Uploads can also arrive as ordinary SH-4 stores.
                if (!(voff & 63u) && WriteWatch::active)
                    WriteWatch::active->upload(voff);
#endif
            }
            return t;
        }
        case 3: {  // area 3: main RAM and its three mirrors
            t.kind = Target::kBytes;
            t.bytes = ram_.get() + (phys & (kRamSize - 1));
            if (write)
                WriteWatch::before(Bank::Ram, ram_.get(), (phys & (kRamSize - 1)), size);
            return t;
        }
        default:
            break;
    }
    if (MmioHandler* h = find(phys_mmio_, phys)) {
        t.kind = Target::kMmio;
        if (on_device_access)
            on_device_access();
        t.mmio = h;
        t.mmio_addr = phys;
        return t;
    }
    if (on_unmapped)
        on_unmapped(a, size, write);
    faults_.record(a, size, write);
    return t;
}

template <typename T>
T DcMemory::load(std::uint32_t a) {
    // Fast path for main RAM (P1 0x8C..0x8F, P2 0xAC..0xAF, P0 0x0C..0x0F) when no watch is set.
    static const char* spec = std::getenv("DREAM_MEM_WATCH");
    if ((!spec || !*spec) &&
        ((a & 0xDC000000u) == 0x8C000000u || (a & 0xFC000000u) == 0x0C000000u)) {
        T v;
        std::memcpy(&v, ram_.get() + (a & (kRamSize - 1)), sizeof(T));
        return v;
    }
    // DREAM_MEM_WATCH also names reads; a context restore that reads outside the block the save
    // just wrote shows up here as an address with no matching store.
    {
        if (spec && *spec) {
            static std::uint32_t lo = 0, hi = 0, every = 1, seen = 0;
            static bool init = false;
            if (!init) {
                init = true;
                char* end = nullptr;
                lo = static_cast<std::uint32_t>(std::strtoul(spec, &end, 16));
                hi = end && *end == ':'
                         ? static_cast<std::uint32_t>(std::strtoul(end + 1, &end, 16))
                         : lo + 4;
                every = end && *end == ':'
                            ? static_cast<std::uint32_t>(std::strtoul(end + 1, &end, 10))
                            : 1;
            }
            const std::uint32_t phys = a & 0x1FFFFFFFu;
            if (phys >= lo && phys < hi && (++seen % (every ? every : 1)) == 0)
                std::fprintf(stderr, "memwatch r %08x size %u\n", phys,
                             static_cast<unsigned>(sizeof(T)));
        }
    }
    const Target t = resolve(a, sizeof(T), false);
    if (t.kind == Target::kBytes) {
        T v;
        std::memcpy(&v, t.bytes, sizeof(T));
        return v;
    }
    if (t.kind == Target::kMmio) {
        // Reading a device is not free either: a status register that clears on read, or a FIFO,
        // changes state, and a replay would read it a second time. Conservative, and the count of
        // skipped calls says how much it costs.
        if (journaling)
            journal_saw_device = true;
        return static_cast<T>(t.mmio->read(t.mmio_addr, sizeof(T)));
    }
    return T{};
}

template <typename T>
void DcMemory::store(std::uint32_t a, T v) {
    static const char* spec = std::getenv("DREAM_MEM_WATCH");
    if ((!spec || !*spec) && !journaling && !tracing_writes() &&
        ((a & 0xDC000000u) == 0x8C000000u || (a & 0xFC000000u) == 0x0C000000u)) {
        WriteWatch::before(Bank::Ram, ram_.get(), (a & (kRamSize - 1)), sizeof(T));
        std::memcpy(ram_.get() + (a & (kRamSize - 1)), &v, sizeof(T));
        return;
    }
    // DREAM_MEM_WATCH=lo:hi[:every]: print stores into one physical window. A pointer that a title
    // overwrites with garbage is otherwise invisible until the jump that uses it.
    {
        if (spec && *spec) {
            static std::uint32_t lo = 0, hi = 0, every = 1, seen = 0;
            static bool init = false;
            if (!init) {
                init = true;
                char* end = nullptr;
                lo = static_cast<std::uint32_t>(std::strtoul(spec, &end, 16));
                hi = end && *end == ':'
                         ? static_cast<std::uint32_t>(std::strtoul(end + 1, &end, 16))
                         : lo + 4;
                every = end && *end == ':'
                            ? static_cast<std::uint32_t>(std::strtoul(end + 1, &end, 10))
                            : 1;
            }
            const std::uint32_t phys = a & 0x1FFFFFFFu;
            if (phys >= lo && phys < hi && (++seen % (every ? every : 1)) == 0)
                std::fprintf(stderr, "memwatch w %08x = %08llx size %u\n", phys,
                             static_cast<unsigned long long>(v), static_cast<unsigned>(sizeof(T)));
        }
    }
    const Target t = resolve(a, sizeof(T), true);
    if (t.kind == Target::kBytes) {
        if (journaling) {
            std::uint64_t old = 0;
            std::memcpy(&old, t.bytes, sizeof(T));
            journal.push_back({a, old,
                               static_cast<std::uint64_t>(static_cast<std::make_unsigned_t<T>>(v)),
                               sizeof(T)});
        }
        std::memcpy(t.bytes, &v, sizeof(T));
        note_ram_write(a, static_cast<std::uint64_t>(static_cast<std::make_unsigned_t<T>>(v)),
                       sizeof(T));
        return;
    }
    if (t.kind == Target::kMmio) {
        // A device write has effects outside memory: it cannot be put back, and repeating it would
        // tell the device twice. Note it and let the caller abandon the comparison.
        if (journaling)
            journal_saw_device = true;
        t.mmio->write(t.mmio_addr, static_cast<std::uint32_t>(v), sizeof(T));
    }
}

void DcMemory::undo_journal() {
    // Newest first, so a location written more than once ends up with what it held at the start.
    for (auto it = journal.rbegin(); it != journal.rend(); ++it) {
        const Target t = resolve(it->addr, it->size, true);
        if (t.kind == Target::kBytes)
            std::memcpy(t.bytes, &it->old_value, it->size);
    }
    journal.clear();
}

void DcMemory::redo_journal() {
    for (const WriteRecord& w : journal) {
        const Target t = resolve(w.addr, w.size, true);
        if (t.kind == Target::kBytes)
            std::memcpy(t.bytes, &w.new_value, w.size);
    }
}

#ifdef DREAM_DEV_INTERPRETER
std::uint16_t DcMemory::code16(std::uint32_t a) {
    if (recording_ && is_fast_ram(a) && !(a & 1)) {
        std::uint16_t op;
        std::memcpy(&op, ram() + (a & (kRamSize - 1)), sizeof op);
        return op;
    }
    return read16(a);
}
#endif

std::uint8_t DcMemory::read8_slow(std::uint32_t a) {
#ifdef DREAM_DEV_INTERPRETER
    if (recording_)
        return static_cast<std::uint8_t>(recording_->capture(a, 1, false));
#endif
    return load<std::uint8_t>(a);
}
std::uint16_t DcMemory::read16_slow(std::uint32_t a) {
#ifdef DREAM_DEV_INTERPRETER
    if (recording_)
        return static_cast<std::uint16_t>(recording_->capture(a, 2, false));
#endif
    return load<std::uint16_t>(a);
}
std::uint32_t DcMemory::read32_slow(std::uint32_t a) {
#ifdef DREAM_DEV_INTERPRETER
    if (recording_)
        return static_cast<std::uint32_t>(recording_->capture(a, 4, false));
#endif
    if ((a & 0xFFFFFFC0u) == 0xFF000000u) {  // CCN: MMU and cache control, exception registers
        switch (a & 0x3Cu) {
            case 0x20:
                return tra;
            case 0x24:
                return expevt;
            case 0x28:
                return intevt;
            case 0x38:
                return qacr_[0];
            case 0x3C:
                return qacr_[1];
            default:
                return ccn_[(a >> 2) & 15];
        }
    }
    return load<std::uint32_t>(a);
}
std::uint64_t DcMemory::read64_slow(std::uint32_t a) {
#ifdef DREAM_DEV_INTERPRETER
    if (recording_)
        return static_cast<std::uint64_t>(recording_->capture(a, 8, false));
#endif
    const Target t = resolve(a, 8, false);
    if (t.kind == Target::kBytes) {
        std::uint64_t v;
        std::memcpy(&v, t.bytes, 8);
        return v;
    }
    if (t.kind == Target::kMmio)
        return static_cast<std::uint64_t>(t.mmio->read(t.mmio_addr, 4)) |
               (static_cast<std::uint64_t>(t.mmio->read(t.mmio_addr + 4, 4)) << 32);
    return 0;
}
void DcMemory::write8_slow(std::uint32_t a, std::uint8_t v) {
#ifdef DREAM_DEV_INTERPRETER
    if (recording_) {
        recording_->capture(a, 1, true, v);
        return;
    }
#endif
    store<std::uint8_t>(a, v);
}
void DcMemory::write16_slow(std::uint32_t a, std::uint16_t v) {
#ifdef DREAM_DEV_INTERPRETER
    if (recording_) {
        recording_->capture(a, 2, true, v);
        return;
    }
#endif
    store<std::uint16_t>(a, v);
}
void DcMemory::write32_slow(std::uint32_t a, std::uint32_t v) {
#ifdef DREAM_DEV_INTERPRETER
    if (recording_) {
        recording_->capture(a, 4, true, v);
        return;
    }
#endif
    if ((a & 0xFFFFFFC0u) == 0xFF000000u) {
        switch (a & 0x3Cu) {
            case 0x20:
                tra = v & 0x3FCu;
                return;
            case 0x24:
                expevt = v & 0xFFFu;
                return;
            case 0x28:
                intevt = v & 0xFFFu;
                return;
            case 0x10:  // MMUCR: TI invalidates every TLB entry and reads back as 0
                ccn_[4] = v & ~4u;
                if (v & 4u)
                    utlb_.invalidate();
                return;
            case 0x38:
                set_qacr(0, v);
                return;
            case 0x3C:
                set_qacr(1, v);
                return;
            default:
                ccn_[(a >> 2) & 15] = v;
                return;  // CCR, PTEH/PTEL/TTB/TEA/PTEA: stored, no effect
        }
    }
    store<std::uint32_t>(a, v);
}
void DcMemory::write64_slow(std::uint32_t a, std::uint64_t v) {
#ifdef DREAM_DEV_INTERPRETER
    if (recording_) {
        recording_->capture(a, 8, true, v);
        return;
    }
#endif
    const Target t = resolve(a, 8, true);
    if (t.kind == Target::kBytes) {
        const std::uint32_t lo = static_cast<std::uint32_t>(v);
        const std::uint32_t hi = static_cast<std::uint32_t>(v >> 32);
        if (journaling) {
            std::uint32_t old_lo = 0, old_hi = 0;
            std::memcpy(&old_lo, t.bytes, 4);
            std::memcpy(&old_hi, t.bytes + 4, 4);
            journal.push_back({a, old_lo, lo, 4});
            journal.push_back({a + 4, old_hi, hi, 4});
        }
        std::memcpy(t.bytes, &v, 8);
        // Two 4-byte reports, the same split the device path below uses, so a pair written here
        // hashes identically to the same pair written as two stores.
        note_ram_write(a, lo, 4);
        note_ram_write(a + 4, hi, 4);
        return;
    }
    if (t.kind == Target::kMmio) {
        t.mmio->write(t.mmio_addr, static_cast<std::uint32_t>(v), 4);
        t.mmio->write(t.mmio_addr + 4, static_cast<std::uint32_t>(v >> 32), 4);
    }
}

bool DcMemory::sq_maps_to_ram(std::uint32_t first, unsigned bursts,
                              std::span<std::uint32_t> offsets) const noexcept {
    if (!offsets.empty() && offsets.size() < bursts)
        return false;
    if ((first & 0xFC00001Fu) != 0xE0000000u || !bursts || bursts > (0xE4000000u - first) / 32)
        return false;
    const unsigned n = (first >> 5) & 1u;
    constexpr unsigned ram = 3u << 2;
    if (!(ccn_[4] & 1u)) {
        if (qacr_[n] != ram || (bursts > 1 && qacr_[n ^ 1] != ram))
            return false;
        if (!offsets.empty())
            for (unsigned i = 0; i < bursts; ++i) offsets[i] = (first + 32 * i) & (kRamSize - 1);
        return true;
    }
    // Use a private copy of the lookup hint. A later page can still require fallback.
    unsigned hint = g_utlb_last_hit;
    for (unsigned i = 0; i < bursts; ++i) {
        const auto addr = first + 32 * i;
        std::uint32_t pa = 0;
        if (utlb_.translate_cached(addr, pa, hint)) {
            if ((pa >> 26) != 3)
                return false;
        } else {
            if (qacr_[(addr >> 5) & 1u] != ram)
                return false;
            pa = addr;
        }
        if (!offsets.empty())
            offsets[i] = pa & (kRamSize - 1);
    }
    return true;
}

bool DcMemory::probe_sq_run(std::uint32_t first, unsigned bursts, SqRun& run) const noexcept {
    if ((first & 0xfc00001fu) != 0xe0000000u || !bursts || bursts > (0xe4000000u - first) / 32 ||
        !fast_ram_write_ || journaling || tracing_writes() || pvr::DrawTrace::current())
        return false;
#ifdef DREAM_NETPLAY
    if (WriteWatch::current())
        return false;
#endif
#ifdef DREAM_DEV_INTERPRETER
    if (recording_)
        return false;
#endif
    run = {first & (kRamSize - 1), g_utlb_last_hit, 0, 0};
    if (!(ccn_[4] & 1u))
        return bursts <= (kRamSize - run.offset) / 32 && sq_maps_to_ram(first, bursts);

    // No mapping can change inside the smallest UTLB page. Carry the
    // temporary hint across pages just as consecutive PREFs would.
    for (unsigned i = 0; i < bursts;) {
        const auto va = first + 32 * i;
        const unsigned n = std::min(bursts - i, (1024u - (va & 1023u)) / 32);
        auto pa = va;
        if (utlb_.translate_cached(va, pa, run.hint)) {
            if ((pa >> 26) != 3)
                return false;
            run.translated += n;
        } else {
            const auto bank = (va >> 5) & 1u;
            if (qacr_[bank] != (3u << 2) || (n > 1 && qacr_[bank ^ 1] != (3u << 2)))
                return false;
            run.missed += n;
        }
        const auto offset = pa & (kRamSize - 1);
        if (!i) {
            run.offset = offset;
            if (bursts > (kRamSize - offset) / 32)
                return false;
        } else if (offset != run.offset + 32 * i) {
            return false;
        }
        i += n;
    }
    return true;
}

void DcMemory::commit_sq_run(const SqRun& run, const StoreQueues& queues) noexcept {
    g_utlb_last_hit = run.hint;
    sq_tlb_flushes += run.translated;
    sq_tlb_misses += run.missed;
    std::memcpy(sq_, queues.data(), sizeof sq_);
}

std::atomic<bool> DcMemory::sq_run_enabled_{false};

void DcMemory::set_sq_run_enabled(bool enabled) noexcept {
    sq_run_enabled_.store(enabled, std::memory_order_relaxed);
}

std::uint8_t* DcMemory::begin_vertex_run(std::uint32_t first, unsigned count) noexcept {
    auto* trace = pvr::DrawTrace::current();
    if (!trace || !trace->ninja())
        return nullptr;
    const auto offset = sq_run_offset(first, count, true);
    if (offset == kRamSize || !trace->reserve_run(offset, first, count))
        return nullptr;
    if (ccn_[4] & 1u)
        sq_tlb_flushes += count;
    WriteWatch::before(Bank::Ram, ram_.get(), offset, count * 32);
    return ram_.get() + offset;
}

std::uint32_t DcMemory::sq_run_offset(std::uint32_t first, unsigned bursts,
                                      bool native) const noexcept {
    if ((first & 0xfc00001fu) != 0xe0000000u || bursts < 2 || bursts > (0xe4000000u - first) / 32 ||
        !fast_ram_write_ || journaling || tracing_writes() ||
        (!native && pvr::DrawTrace::current()))
        return kRamSize;
    auto pa = first;
    if (ccn_[4] & 1u) {
        // Even the smallest UTLB page covers the run. Only reuse the current hit:
        // changing the hint here would change the state captured by a checkpoint.
        auto hint = g_utlb_last_hit;
        if (bursts > (1024u - (first & 1023u)) / 32 || !utlb_.translate_cached(first, pa, hint) ||
            hint != g_utlb_last_hit || (pa >> 26) != 3)
            return kRamSize;
    } else if (qacr_[0] != (3u << 2) || qacr_[1] != (3u << 2)) {
        return kRamSize;
    }
    const auto offset = pa & (kRamSize - 1);
    return bursts <= (kRamSize - offset) / 32 ? offset : kRamSize;
}

// PREF @Rn with Rn in the store-queue area: the 32 bytes of SQ0 or SQ1 (address bit 5) land at
// physical (QACRn.AREA << 26) | (Rn & 0x03FFFFE0); SH7750 manual 4.6 and Flycast storeq.cpp.
// With MMUCR.AT set the UTLB maps Rn instead and QACR is not used. A miss raises a TLB miss on
// hardware; here the burst takes the QACR route and is counted, so a title that depends on the
// exception shows in the report instead of faulting.
void DcMemory::sq_flush(std::uint32_t a) {
#ifdef DREAM_DEV_INTERPRETER
    if (recording_) {
        recording_->capture(a, 32, true);
        return;
    }
#endif
    const unsigned n = (a >> 5) & 1;
    std::uint32_t dest = (qacr_[n] << 24) | (a & 0x03FFFFE0u);
    if (ccn_[4] & 1u) {
        std::uint32_t pa = 0;
        if (utlb_.translate(a & 0xFFFFFFE0u, pa)) {
            dest = pa;
            ++sq_tlb_flushes;
        } else {
            ++sq_tlb_misses;
        }
    }
    const std::uint32_t* words = sq_[n];
    const std::uint32_t phys_dest = dest & 0x1FFFFFFFu;
    if ((phys_dest >> 26) == 3) {
        const auto off = phys_dest & (kRamSize - 1);
        if (auto* trace = pvr::DrawTrace::for_burst())
            trace->store(off, a & ~31u, words);
        if (!journaling && !tracing_writes()) {
            before_sq_ram(ram_.get(), off);
#if defined(_M_X64) || defined(__x86_64__)
            if (auto* host = pvr::HostDraw::current();
                host && host->may_store_packet(off) && host->store_packet(off, words))
                return;
#endif
            std::memcpy(ram_.get() + off, words, 32);
            return;
        }
    }
    if (!journaling && !tracing_writes()) {
        if ((phys_dest >> 26) == 1 && (phys_dest & 0x01000000u) == 0) {
            const std::uint32_t voff = phys_dest & 0x007FFFFFu;
            WriteWatch::before(Bank::Vram, vram_.get(), voff, 32);
#ifdef DREAM_NETPLAY
            if (WriteWatch::active)
                WriteWatch::active->upload(voff);
#endif
            std::memcpy(vram_.get() + voff, words, 32);
            pending_vram_[voff / kVramPage] = true;
            return;
        }
    }
    if ((phys_dest >> 26) == 1 && (phys_dest & 0x01000000u) != 0) {
        // 32-bit VRAM view interleaves words across the two banks; write word by word.
        const std::uint32_t base_off = phys_dest & 0x007FFFFFu;
        WriteWatch::Batch writes;
        for (unsigned i = 0; i < 8; ++i) {
            const std::uint32_t voff = vram_map32((base_off + 4 * i) & 0x007FFFFFu);
            if (journaling) {
                std::uint32_t old = 0;
                std::memcpy(&old, vram_.get() + voff, 4);
                journal.push_back({dest + 4 * i, old, words[i], 4});
            }
            writes.before(Bank::Vram, vram_.get(), voff, 4);
            std::memcpy(vram_.get() + voff, &words[i], 4);
            pending_vram_[voff / kVramPage] = true;
        }
        if (tracing_writes())
            for (unsigned i = 0; i < 8; ++i) note_ram_write(dest + 4 * i, words[i], 4);
        return;
    }
    const Target t = resolve(dest, 4, true);
    if (t.kind == Target::kBytes) {
        if (journaling)
            for (unsigned i = 0; i < 8; ++i) {
                std::uint32_t old = 0;
                std::memcpy(&old, t.bytes + 4 * i, 4);
                journal.push_back({dest + 4 * i, old, words[i], 4});
            }
        std::memcpy(t.bytes, words, 32);
        // A burst into RAM is eight stores as far as anything watching memory is concerned. Until
        // this was here the hash and the watch saw none of them.
        if (tracing_writes())
            for (unsigned i = 0; i < 8; ++i) note_ram_write(dest + 4 * i, words[i], 4);
        return;
    }
    if (t.kind == Target::kMmio) {
        // A burst into a device is how a title hands the graphics hardware a display list. It
        // cannot be taken back and must not be sent twice, so a function that does one cannot be
        // replayed; without this the comparison sends every display list to the Tile Accelerator
        // twice and then blames the emitter for the difference.
        if (journaling)
            journal_saw_device = true;
        if (auto* trace = pvr::DrawTrace::for_burst();
            trace && t.mmio_addr >= pvr::Core::kFifoBase && t.mmio_addr < pvr::Core::kYuvBase) {
            if (auto* core = dynamic_cast<pvr::Core*>(t.mmio)) {
                const auto first = static_cast<std::uint32_t>(core->ta.stream.size());
                if (trace->kamui()) {
                    // The first-data callback may alter the SQ before it
                    // reaches the TA. Index the accepted packet, exactly once.
                    trace->begin_transfer();
                    t.mmio->write_burst(t.mmio_addr, words);
                    trace->direct(first, a & ~31u, core->ta.stream);
                    return;
                }
                trace->event(pvr::DrawTrace::Direct, {first, a & ~31u}, {words, 8});
            }
        }
        t.mmio->write_burst(t.mmio_addr, words);
    }
}

}  // namespace dream::mem

namespace dream::sh4 {

bool fill_sq_pair(Memory& m, std::uint32_t src, std::uint32_t dst, std::uint32_t& last) noexcept {
    if ((dst & 0xfc00001fu) != 0xe0000000u || dst > 0xe3ffffc0u || !m.fast_writes_enabled())
        return false;
    const auto* bytes = m.ram_group<64, 4, false>(src);
    const auto* dc = dynamic_cast<mem::DcMemory*>(&m);
    if (!bytes || !dc || dc->tracing_writes())
        return false;
    // Bit 5 selects the first queue. Neither queue is flushed until the original PREF.
    for (unsigned i = 0; i < 64; i += 4) {
        last = Memory::group_read<std::uint32_t>(bytes + i);
        m.sq_write32(dst + i, last);
    }
    return true;
}

}  // namespace dream::sh4
