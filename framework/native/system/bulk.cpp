#include "native/system/bulk.h"

#include <algorithm>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"

#include "native/movstr.h"
#include "native/sdk.h"
#include "native/timing.h"

namespace dream::native::bulk {
namespace {

using U32 = std::uint32_t;
using U8 = std::uint8_t;
using mem::DcMemory;
using sh4::Ctx;
constexpr U32 size = DcMemory::kRamSize;
constexpr U32 offset(U32 a) noexcept {
    return a & (size - 1);
}

// Charges below are for the reviewed issue-timing paths in native_bulk.py.
// A deadline *at* the return cycle still belongs to the original translation.
bool fits(const Ctx& c, U32 cycles) noexcept {
    return timing::Path{cycles}.fits(c);
}

bool span(const Memory& m, U32 a, U32 n, U32 align = 1) noexcept {
    return n && n <= size && !(a & (align - 1)) && m.stable_poll_address(a, n);
}

bool disjoint(U32 a, U32 n, U32 b, U32 k) noexcept {
    return offset(a) + n <= offset(b) || offset(b) + k <= offset(a);
}

bool safe_stack(const Ctx& c, const Memory& m, U32 bytes, U32 dst, U32 n, U32 src, U32 reads) {
    const auto frame = c.r[15] - bytes;
    return span(m, frame, bytes, 4) && disjoint(frame, bytes, dst, n) &&
           disjoint(frame, bytes, src, reads);
}

U32 load(const U8* p, U32 width) noexcept {
    if (width == 1)
        return static_cast<U32>(static_cast<std::int8_t>(*p));
    if (width == 2) {
        std::int16_t word;
        std::memcpy(&word, p, sizeof(word));
        return static_cast<U32>(word);
    }
    U32 word;
    std::memcpy(&word, p, sizeof(word));
    return word;
}

// Capture a block immediately before overwriting it, in guest traversal order.
// A reverse SHC loop may first touch the last block, even through a RAM mirror.
template <typename Writer>
void store(U8* ram, U32 dst, U32 bytes, bool reverse, Writer write) {
    const auto base = offset(dst);
#ifdef DREAM_NETPLAY
    if (mem::WriteWatch::current()) {
        constexpr auto block = mem::WriteWatch::block;
        for (U32 done = 0; done < bytes;) {
            const auto room =
                reverse ? 1 + (base + bytes - done - 1) % block : block - (base + done) % block;
            const auto n = std::min(bytes - done, room);
            const auto i = reverse ? bytes - done - n : done;
            mem::WriteWatch::before(mem::Bank::Ram, ram, base + i, n);
            write(ram + base + i, i, n);
            done += n;
        }
        return;
    }
#else
    (void)reverse;
#endif
    write(ram + base, 0, bytes);
}

void copy(U8* ram, U32 dst, U32 src, U32 bytes, bool reverse = false) {
    store(ram, dst, bytes, reverse,
          [&](U8* out, U32 i, U32 n) { std::memcpy(out, ram + offset(src) + i, n); });
}

void fill(U8* ram, U32 dst, U32 value, U32 bytes, U32 width) {
    store(ram, dst, bytes, false, [&](U8* out, U32, U32 n) {
        if (width == 1) {
            std::memset(out, static_cast<U8>(value), n);
        } else {
            // Both the starting address and the block size are multiples of width.
            for (U32 i = 0; i < n; i += width) std::memcpy(out + i, &value, width);
        }
    });
}

bool sy_memory(Ctx& c, DcMemory& m, Op op) {
    constexpr U32 units[] = {1, 2, 4, 32, 1, 2, 4, 8, 32};
    const auto unit = units[static_cast<unsigned>(op)];
    const auto dst = c.r[4], arg = c.r[5], n = c.r[6];
    if (!n || n > size / unit || (unit >= 8 && (c.fpscr & sh4::FPSCR_SZ)))
        return false;
    const auto bytes = unit * n;
    // Keep the paired stores and the initial MOVCA.L within a single watch block.
    if (!span(m, dst, bytes, unit))
        return false;
    auto* ram = m.ram();
    if (op <= Op::Copy32) {
        const auto cycles = (unit == 32 ? 14 : 4) * n + 3;
        if (!fits(c, cycles) || !span(m, arg, bytes, unit) || !disjoint(dst, bytes, arg, bytes))
            return false;
        const auto* tail = ram + offset(arg) + bytes - unit;
        if (unit == 32)
            std::memcpy(c.fr, tail, 32);
        else
            c.r[0] = load(tail, unit);
        copy(ram, dst, arg, bytes);
        c.r[5] += bytes;
        c.cycles += cycles;
    } else {
        const auto cycles = unit == 32 ? 8 * n + 8 : 3 * n + (unit == 8 ? 5 : 2);
        if (!fits(c, cycles))
            return false;
        fill(ram, dst, arg, bytes, std::min(unit, 4u));
        if (unit >= 8) {
            c.fpul = arg;
            std::memcpy(&c.fr[0], &arg, 4);
            std::memcpy(&c.fr[1], &arg, 4);
        }
        if (unit == 32) {
            c.r[1] = dst + bytes;
            c.r[4] += 32;
        }
        c.cycles += cycles;
    }
    c.r[4] += bytes;
    c.r[6] = 0;
    c.t = true;
    return true;
}

bool mvn(Ctx& c, DcMemory& m, Op op, U32 table) {
    const auto n = c.r[0], dst = c.r[1], src = c.r[2];
    const bool slow = op == Op::SlowMvn;
    const auto align = slow ? 1u : 4u;
    if (!n || n > size || (n & (align - 1)))
        return false;
    const bool jump = !slow && n <= 64;
    // The paired large-copy loop exits on a speculative load past the end.
    const auto reads = !slow && !jump ? n + 4 : n;
    if (!span(m, dst, n, align) || !span(m, src, reads, align) || !disjoint(dst, n, src, reads) ||
        !safe_stack(c, m, slow ? 12 : (jump ? 4 : 8), dst, n, src, reads))
        return false;
    const auto sp = c.r[15];
    auto* ram = m.ram();
    if (slow) {
        const auto cycles = 10 + 4 * n + (n - 1) / 4 + (n % 4 != 0);
        if (!fits(c, cycles))
            return false;
        m.write32(sp - 4, c.r[2]);
        m.write32(sp - 8, c.r[3]);
        m.write32(sp - 12, c.r[4]);
        copy(ram, dst, src, n);
        c.r[0] = load(ram + offset(src) + n - 1, 1);
        c.r[1] += n & ~3u;
        c.cycles += cycles;
    } else if (jump) {
        const auto cycles = 13 + 3 * (n / 4);
        if (!fits(c, cycles) || !span(m, table, n + 4, 4) || !disjoint(sp - 4, 4, table + n, 4) ||
            m.read32(table + n) != table - 6 - n)
            return false;
        m.write32(sp - 4, c.r[3]);
        copy(ram, dst, src, n, true);
        c.r[0] = m.read32(src);
        c.cycles += cycles;
    } else {
        const auto cycles = 14 + 9 * (n / 8) + (n % 8 ? 4 : 0);
        if (!fits(c, cycles))
            return false;
        m.write32(sp - 4, c.r[3]);
        m.write32(sp - 8, c.r[2]);
        copy(ram, dst, src, n);
        c.r[0] = m.read32(src + n);
        c.r[1] += n & ~7u;
        c.cycles += cycles;
    }
    c.t = jump;
    return true;
}

bool shc_copy(Ctx& c, DcMemory& m) {
    const auto dst = c.r[4], src = c.r[5], n = c.r[6];
    if (!span(m, dst, n) || !span(m, src, n) || !disjoint(dst, n, src, n) ||
        !safe_stack(c, m, 12, dst, n, src, n))
        return false;
    // Guest address comparison selects the path. Physical offsets were only
    // used for the alias checks above, never for branch or register results.
    const bool reverse = dst >= src;
    const auto low = (dst | src | n) & 3u;
    const auto width = !low ? 4u : low == 2 ? 2u : 1u;
    const auto setup = reverse ? (width == 1   ? 22
                                  : width == 2 ? 29
                                               : 28)
                               : (width == 1   ? 23
                                  : width == 2 ? 26
                                               : 25);
    const auto cycles = setup + 4 * (n / width);
    if (!fits(c, cycles))
        return false;
    m.write32(c.r[15] - 4, c.r[13]);
    m.write32(c.r[15] - 8, c.r[12]);
    m.write32(c.r[15] - 12, c.r[11]);
    copy(m.ram(), dst, src, n, reverse);
    c.r[0] = dst;
    if (width != 1)
        c.r[1] = 3;
    c.r[2] = reverse ? 1 : 0;
    c.r[3] = load(m.ram() + offset(src) + (reverse ? 0 : n - width), width);
    if (reverse) {
        c.r[5] = width == 2 ? src : dst;
        c.r[7] = width == 2 ? dst : src;
    } else {
        if (width != 1)
            c.r[5] += n;
        c.r[7] = dst + n;
    }
    c.r[6] = 0;
    c.t = true;
    c.cycles += cycles;
    return true;
}

bool shc_bytes(Ctx& c, DcMemory& m, Op op) {
    const auto a = c.r[4], b = c.r[5], n = c.r[6];
    auto* ram = m.ram();
    // Bound the host scan even when the guest supplies a missing terminator.
    constexpr U32 limit = 4096;
    if (op == Op::Strlen) {
        const auto bound = std::min(limit, size - offset(a));
        if (!span(m, a, bound))
            return false;
        const auto* begin = ram + offset(a);
        const auto* end = static_cast<const U8*>(std::memchr(begin, 0, bound));
        if (!end)
            return false;
        const auto len = static_cast<U32>(end - begin);
        const auto cycles = 9 + 6 * len;
        if (!fits(c, cycles))
            return false;
        c.r[0] = c.r[5] = len;
        c.r[3] = 0;
        c.r[4] += len + 1;
        c.t = true;
        c.cycles += cycles;
        return true;
    }
    if (!span(m, a, n))
        return false;
    if (op == Op::Memset) {
        const auto cycles = 4 * n + 5;
        if (!fits(c, cycles))
            return false;
        fill(ram, a, b, n, 1);
        c.r[0] = a;
        c.r[3] = 0;
        c.r[7] = n;
        c.t = true;
        c.cycles += cycles;
        return true;
    }
    if (n > limit || !span(m, b, n))
        return false;
    const auto* right = ram + offset(b);
    if (op == Op::Strncmp) {
        const auto* left = ram + offset(a);
        U32 i = 0;
        while (i + 1 < n && left[i] && left[i] == right[i]) ++i;
        const bool equal = left[i] == right[i];
        const bool exhausted = equal && left[i];
        const auto cycles = 15 + 14 * i + (!equal ? 6 : exhausted ? 13 : 11);
        if (!fits(c, cycles))
            return false;
        c.r[0] = U32{left[i]} - right[i];
        c.r[2] = equal ? a + i : load(right + i, 1);
        c.r[3] = right[i];
        c.r[4] += i + 1;
        c.r[5] = i + exhausted;
        c.r[7] = b + i;
        c.t = equal;
        c.cycles += cycles;
        return true;
    }
    if (op != Op::Strncpy || !disjoint(a, n, b, n))
        return false;
    const auto* end = static_cast<const U8*>(std::memchr(right, 0, n));
    const auto len = end ? static_cast<U32>(end - right) : n;
    const auto cycles = end ? 13 + 10 * len + 4 * (n - len) : 9 + 10 * n;
    if (!fits(c, cycles))
        return false;
    if (len)
        copy(ram, a, b, len);
    if (len < n)
        fill(ram, a + len, 0, n - len, 1);
    c.r[0] = a;
    c.r[1] = 0;
    c.r[3] = end ? 0 : load(right + n - 1, 1);
    c.r[5] = n;
    c.r[7] = a + n;
    c.t = true;
    c.cycles += cycles;
    return true;
}

bool timer(Ctx& c, Op op) {
    if (op == Op::DiffCount && fits(c, 4)) {
        c.r[0] = c.r[5] - c.r[4];
        c.cycles += 4;
        return true;
    }
    if (op == Op::MicroToCount && fits(c, 16)) {
        c.r[5] = 100;
        c.r[3] = U32(-7);
        c.r[2] = c.macl = (c.r[4] >> 7) * 100;
        c.r[0] = (((c.r[4] & 127) * 100) >> 7) + c.r[2];
        c.cycles += 16;
        return true;
    }
    return false;
}

}  // namespace

bool try_bulk(Ctx& c, Memory& m, Op op, U32 table) noexcept {
    const auto module = op <= Op::Set32     ? sdk::Module::SyMemory
                        : op <= Op::Strncpy ? sdk::Module::Shc
                                            : sdk::Module::Timer;
    if (!sdk::enabled(module) || m.journaling || m.hash_writes)
        return sdk::record(module, false);
#ifdef DREAM_DEV_INTERPRETER
    if (m.observer)
        return sdk::record(module, false);
#endif
    if (module == sdk::Module::Timer)
        return sdk::record(module, timer(c, op));
    auto* dc = dynamic_cast<DcMemory*>(&m);
    if (!dc || dc->tracing_writes() || !m.fast_writes_enabled())
        return sdk::record(module, false);
    if (module == sdk::Module::SyMemory)
        return sdk::record(module, sy_memory(c, *dc, op));
    // The delegated computed-jump helper records its own outcome.
    if (op == Op::QuickEven || op == Op::QuickOdd)
        return try_movstr(c, m, table, op == Op::QuickOdd);
    if (op <= Op::QuickOdd)
        return sdk::record(module, mvn(c, *dc, op, table));
    if (op == Op::Memcpy)
        return sdk::record(module, shc_copy(c, *dc));
    return sdk::record(module, shc_bytes(c, *dc, op));
}

}  // namespace dream::native::bulk
