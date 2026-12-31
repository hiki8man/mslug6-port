#include "dream/runtime/holly/sysblock.h"
#include "dream/runtime/pvr/core.h"
#include "dream/runtime/pvr/draw_trace.h"
#include "dream/runtime/sh4/dmac.h"
#include "dream/runtime/system.h"

#include "doctest.h"

using namespace dream;

namespace {
struct Rig {
    System sys;
    pvr::Core core{sys.sched, sys.holly, sys.spg, sys.memory};
    sh4::Dmac dmac{sys.memory};
    holly::SysBlock sb{dmac, sys.holly, sys.memory, core};
    Rig() {
        sys.memory.map_mmio(pvr::Core::kRegBase, pvr::Core::kRegEnd, &core);
        sys.memory.map_mmio(pvr::Core::kFifoBase, pvr::Core::kFifoEnd, &core);
        sys.memory.map_p4(sh4::Dmac::kBase, sh4::Dmac::kEnd, &dmac);
        sys.memory.map_mmio(holly::SysBlock::kBase, holly::SysBlock::kEnd, &sb);
    }
    // Katana's DMA init: channel 2 armed for DDT, controller enabled, then the SB registers.
    void arm_ch2(std::uint32_t src, std::uint32_t dst, std::uint32_t len) {
        auto& m = sys.memory;
        m.write32(0xFFA00020u, src);          // SAR2
        m.write32(0xFFA00028u, len / 32);     // DMATCR2
        m.write32(0xFFA0002Cu, 0x00001201u);  // CHCR2: DE, external request, 32-byte units
        m.write32(0xFFA00040u, 0x00008201u);  // DMAOR: DDT | DME
        m.write32(0xA05F6800u, dst);          // SB_C2DSTAT
        m.write32(0xA05F6804u, len);          // SB_C2DLEN
    }
    void start_ch2() { sys.memory.write32(0xA05F6808u, 1); }
};
}  // namespace

TEST_CASE("dmac: registers read back as written, DMAOR flags and CHCR.TE clear only by writing 0") {
    Rig r;
    auto& m = r.sys.memory;
    m.write32(0xFFA00040u, 0x8201u);
    CHECK(m.read32(0xFFA00040u) == 0x8201u);  // the Katana init loop polls for exactly this
    m.write32(0xFFA00020u, 0x0C100000u);
    m.write32(0xFFA0002Cu, 0x1201u);
    CHECK(m.read32(0xFFA00020u) == 0x0C100000u);
    CHECK(m.read32(0xFFA0002Cu) == 0x1201u);
    r.dmac.complete(2);
    CHECK((m.read32(0xFFA0002Cu) & sh4::Dmac::kTe) != 0);
    m.write32(0xFFA0002Cu, 0x1203u);  // writing TE=1 leaves it set
    CHECK((m.read32(0xFFA0002Cu) & sh4::Dmac::kTe) != 0);
    m.write32(0xFFA0002Cu, 0x1201u);  // writing 0 clears it
    CHECK((m.read32(0xFFA0002Cu) & sh4::Dmac::kTe) == 0);
    r.dmac.address_error();
    CHECK((m.read32(0xFFA00040u) & sh4::Dmac::kAe) != 0);
    m.write32(0xFFA00040u, 0x8205u);  // AE written 1: stays
    CHECK((m.read32(0xFFA00040u) & sh4::Dmac::kAe) != 0);
    m.write32(0xFFA00040u, 0x8201u);  // AE written 0: cleared
    CHECK(m.read32(0xFFA00040u) == 0x8201u);
    CHECK(r.sb.reg(holly::SysBlock::kSbRev) == 0x0Bu);
    CHECK(m.read32(0xA05F689Cu) == 0x0Bu);
    CHECK(m.read32(0xA05F6880u) == 8u);  // TA FIFO free slots
}

TEST_CASE("sysblock: channel-2 DMA feeds the TA FIFO in 32-byte chunks and completes") {
    Rig r;
    auto& m = r.sys.memory;
    // Two chunks: a polygon header for the opaque list and a vertex; the parser counts both.
    const std::uint32_t src = 0x0C100000u;
    for (unsigned i = 0; i < 16; ++i)
        m.write32(src + 4 * i, i == 0 ? (4u << 29) : i == 8 ? (7u << 29) : 0x3F800000u);
    r.arm_ch2(src, 0x10000000u, 64);
    CHECK(r.core.ta.chunks == 0);
    r.start_ch2();
    CHECK(r.core.ta.chunks == 2);
    CHECK(r.sb.ch2_transfers == 1);
    CHECK(r.sb.ch2_ta_bytes == 64);
    CHECK(m.read32(0xA05F6808u) == 0);                     // SB_C2DST clears
    CHECK(m.read32(0xA05F6804u) == 0);                     // SB_C2DLEN clears
    CHECK((m.read32(0xFFA0002Cu) & sh4::Dmac::kTe) != 0);  // channel done
    CHECK(m.read32(0xFFA00028u) == 0);
    CHECK(r.sys.holly.raised(holly::Irq::Ch2Dma));
}

TEST_CASE("sysblock: bulk polygons stop at both callbacks and credit no extra IRQ") {
    using Trace = pvr::DrawTrace;
    using Core = pvr::Core;
    Rig r;
    auto& m = r.sys.memory;
    constexpr std::uint32_t src = 0x0c002000;
    constexpr std::uint32_t packets[] = {0x808c000a, 0xe0000000, 0xe0000000, 0xf0000000,
                                         0x808c000a, 0xe0000000, 0xe0000000, 0xf0000000,
                                         0,          0x828c000a, 0xe0000000, 0};
    for (unsigned i = 0; i < 12; ++i) m.write32(src + 32 * i, packets[i]);
    const auto current = [&] { return r.core.reg(Core::kTaItpCurrent); };
    const auto initial = current();
    unsigned ends = 0;
    r.core.on_first_ta_data = [&] {
        m.write32(src, 0);
        m.write32(src + 36, 13);
    };
    const auto signal = r.core.ta.on_list_end;
    r.core.ta.on_list_end = [&](unsigned list) {
        CHECK_FALSE(r.sys.holly.raised(holly::Irq::Ch2Dma));
        CHECK(current() == initial + (ends ? 11u : 8u) * 32);
        CHECK(list == ends * 2);
        if (!ends)
            m.write32(src + 32 * 10 + 4, 17);
        ++ends;
        signal(list);
    };
    Trace trace(
        [](void*, Trace::Event, std::span<const unsigned>, std::span<const std::byte>) noexcept {},
        nullptr, true);
    trace.policy(Trace::Policy::Ninja);
    r.arm_ch2(src, Core::kFifoBase, 12 * 32);
    r.start_ch2();
    CHECK(ends == 2);
    CHECK(current() == initial + 12 * 32);
    CHECK(r.core.ta.lists[0].polygons == 2);
    CHECK(r.core.ta.lists[0].vertices == 6);
    CHECK(r.core.ta.lists[2].vertices == 1);
    CHECK(r.core.ta.chunks == 12);
    REQUIRE(r.core.ta.stream.size() == 96);
    CHECK(r.core.ta.stream[0] == packets[0]);
    CHECK(r.core.ta.stream[9] == 13);
    CHECK(r.core.ta.stream[81] == 17);
    CHECK(r.sys.holly.raised(holly::Irq::Ch2Dma));
    if (Trace::current()) {
        CHECK(trace.bulk.ch2_runs == 2);
        CHECK(trace.bulk.ch2_packets == 8);
    }
}

TEST_CASE("sysblock: a TA DMA run preserves RAM mirrors, packet order and list-end visibility") {
    using SB = holly::SysBlock;
    using Core = pvr::Core;
    struct Restore {
        ~Restore() { SB::set_ta_ram_dma_enabled(false); }
    } restore;
    for (const bool enabled : {false, true}) {
        SB::set_ta_ram_dma_enabled(enabled);
        Rig r;
        auto& m = r.sys.memory;
        // Split a 64-byte polygon header at a physical RAM mirror. Its
        // second half and the second half of a vertex both resemble EOL.
        constexpr std::uint32_t src = 0x0cff'ffe0u;
        constexpr std::uint32_t packets[] = {0x8000002cu, 0, 0x80000018u, 0xe0000000u,
                                             0,           0, 0x80000000u};
        for (unsigned i = 0; i < 7; ++i) m.write32(src + 32 * i, packets[i]);
        const auto current = [&] { return r.core.read(Core::kRegBase + Core::kTaItpCurrent, 4); };
        const auto initial = current();
        unsigned starts = 0, ends = 0;
        r.core.on_first_ta_data = [&] {
            ++starts;
            CHECK(r.core.ta.stream.empty());
            CHECK(current() == initial);
            m.write32(src + 4, 0xbad0u);       // first packet already latched
            m.write32(src + 32 + 4, 0xfeedu);  // following packet still in RAM
        };
        const auto signal = r.core.ta.on_list_end;
        r.core.ta.on_list_end = [&](unsigned list) {
            ++ends;
            CHECK(list == 0);
            CHECK_FALSE(r.sys.holly.raised(holly::Irq::Ch2Dma));
            CHECK(r.core.ta.stream.size() == 48);
            CHECK(current() == initial + 5 * 32);
            m.write32(src + 6 * 32 + 4, 0xcafeu);
            signal(list);
        };
        r.arm_ch2(src, Core::kFifoBase, 7 * 32);
        r.start_ch2();
        CHECK(starts == 1);
        CHECK(ends == 1);
        CHECK(current() == initial + 7 * 32);
        REQUIRE(r.core.ta.stream.size() == 56);
        CHECK(r.core.ta.stream[1] == 0);
        CHECK(r.core.ta.stream[9] == 0xfeedu);
        CHECK(r.core.ta.stream[49] == 0xcafeu);
        CHECK(r.sys.holly.raised(holly::Irq::Ch2Dma));
    }
}

TEST_CASE(
    "sysblock: channel-2 DMA to the texture area lands in VRAM and advances the destination") {
    Rig r;
    auto& m = r.sys.memory;
    const std::uint32_t src = 0x0C200000u;
    for (unsigned i = 0; i < 16; ++i) m.write32(src + 4 * i, 0xA0000000u + i);
    m.write32(0xA05F6884u, 0);  // LMMODE0: 64-bit path
    r.arm_ch2(src, 0x11000000u | 0x00100000u, 64);
    r.start_ch2();
    CHECK(r.sb.ch2_texture_bytes == 64);
    CHECK(m.read32(0xA4100000u) == 0xA0000000u);  // 64-bit VRAM view
    CHECK(m.read32(0xA410003Cu) == 0xA000000Fu);
    CHECK(m.read32(0xA05F6800u) == 0x11100040u);  // SB_C2DSTAT advanced past the data
    CHECK(r.core.ta.chunks == 0);
    CHECK(r.sys.holly.raised(holly::Irq::Ch2Dma));
    // 32-bit path through LMMODE0 = 1 interleaves into the other view.
    r.sys.holly.reset();
    m.write32(0xA05F6884u, 1);
    r.arm_ch2(src, 0x11000000u | 0x00200000u, 32);
    r.start_ch2();
    CHECK(m.read32(0xA5200000u) == 0xA0000000u);
    CHECK(m.read32(0xA520001Cu) == 0xA0000007u);
}

TEST_CASE("sysblock: channel-2 DMA refuses a source outside RAM and a controller not in DDT mode") {
    Rig r;
    auto& m = r.sys.memory;
    r.arm_ch2(0x0C100000u, 0x10000000u, 32);
    m.write32(0xFFA00040u, 0x0001u);  // DDT off
    r.start_ch2();
    CHECK(r.sb.ch2_errors == 1);
    CHECK(r.core.ta.chunks == 0);
    CHECK_FALSE(r.sys.holly.raised(holly::Irq::Ch2Dma));
    r.arm_ch2(0x04000000u, 0x10000000u, 32);  // VRAM is not a legal source
    r.start_ch2();
    CHECK(r.sb.ch2_errors == 2);
    CHECK((m.read32(0xFFA00040u) & sh4::Dmac::kAe) != 0);
    CHECK(r.sys.holly.raised(holly::Irq::Ch2Dma));
    CHECK(r.core.ta.chunks == 0);
}

TEST_CASE("dmac: auto-request manual DMA copies memory and sets TE") {
    Rig r;
    auto& m = r.sys.memory;
    for (unsigned i = 0; i < 8; ++i) m.write32(0x0C300000u + 4 * i, 0x100 + i);
    m.write32(0xFFA00040u, 0x0001u);      // DME
    m.write32(0xFFA00000u, 0x0C300000u);  // SAR0
    m.write32(0xFFA00004u, 0x0C300100u);  // DAR0
    m.write32(0xFFA00008u, 8);            // 8 longwords
    // CHCR0: DM=inc (bit 14), SM=inc (bit 12), RS=4 auto request (bits 11:8), TS=longword (bits 6:4
    // = 3), DE
    m.write32(0xFFA0000Cu, (1u << 14) | (1u << 12) | (4u << 8) | (3u << 4) | 1u);
    CHECK(r.dmac.manual_transfers == 1);
    CHECK(m.read32(0x0C300100u) == 0x100u);
    CHECK(m.read32(0x0C30011Cu) == 0x107u);
    CHECK((m.read32(0xFFA0000Cu) & sh4::Dmac::kTe) != 0);
    CHECK(m.read32(0xFFA00008u) == 0);
}
