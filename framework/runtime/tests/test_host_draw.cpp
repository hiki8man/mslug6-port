#include <array>
#include <cstdint>
#include <vector>

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/holly/sysblock.h"
#include "dream/runtime/pvr/core.h"
#include "dream/runtime/pvr/host_draw.h"
#include "dream/runtime/sh4/dmac.h"
#include "dream/runtime/system.h"

#include "doctest.h"

namespace {
using namespace dream;
using pvr::Core;
using pvr::HostDraw;
using Word = std::uint32_t;

struct HostRig {
    System sys;
    Core core{sys.sched, sys.holly, sys.spg, sys.memory};
    void init(Word isp) {
        core.write(Core::kRegBase + Core::kTaIspBase, isp, 4);
        core.write(Core::kRegBase + Core::kTaListInit, 0x80000000, 4);
    }
    void draw(Word isp) {
        core.write(Core::kRegBase + Core::kParamBase, isp, 4);
        core.write(Core::kRegBase + Core::kStartRender, 1, 4);
    }
};

TEST_CASE("host draw: an inactive consumer never leaves holes in the TA stream") {
    HostRig rig;
    HostDraw disabled(rig.sys.memory, false);
    CHECK(HostDraw::current() == nullptr);
    CHECK_FALSE(rig.core.write_native(0x80000000, 3));
    CHECK(rig.core.ta.stream.empty());
    CHECK(rig.core.reg(Core::kTaItpCurrent) == 0);
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
constexpr Word start = 0x102000;
constexpr Word pcw = 0x80000002;
constexpr std::array<Word, 12> data{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

// Untextured vertices rewrite XYZ and colour only. The other words belong
// to the alternating store queues, starting with queue 1 at the header.
std::vector<Word> triangle(Word tag) {
    return {pcw,        tag, 0, 0, 54, 55, 56, 57, 0xe0000000, 1, 2,  3,  44, 45, 4,  47,
            0xe0000000, 5,   6, 7, 54, 55, 8,  57, 0xf0000000, 9, 10, 11, 44, 45, 12, 47};
}

void submit(HostRig& rig, HostDraw& host, Word off, Word tag) {
    pvr::HostStrip::Queues before{
        {{40, 41, 42, 43, 44, 45, 46, 47}, {50, 51, 52, 53, 54, 55, 56, 57}}};
    REQUIRE(HostDraw::current() == &host);
    REQUIRE(host.submit(rig.sys.memory, off, 32, {pcw, tag, 0, 0}, before,
                        reinterpret_cast<const std::uint8_t*>(data.data()), 16, 3));
}

// Exercise the SQ fast rejection in DcMemory as well as HostDraw's FIFO importer.
void flush_ram(mem::DcMemory& m, Word offset, const Word* packet) {
    const Word queue = 0xe0000000u + offset;
    m.set_qacr((queue >> 5) & 1, 3u << 2);
    for (unsigned i = 0; i < 8; ++i) m.sq_write32(queue + i * 4, packet[i]);
    m.sq_flush(queue);
}

TEST_CASE("host draw: register a verified range before CH2 and recheck the current descriptor") {
    HostRig rig;
    auto& m = rig.sys.memory;
    HostDraw host(m, true);
    REQUIRE(HostDraw::current() == &host);
    constexpr Word desc = 0x8c002000;
    Word config = desc + 32;
    pvr::VertexLayoutSpec spec{};
    SUBCASE("adjacent config") {}
    SUBCASE("explicit config survives automatic observation") {
        config = 0x8c004000;
        spec = {0x200, 0x28, 0};
    }
    const auto field = config + spec.descriptor_offset;
    m.write32(config, spec.config_size);
    m.write32(config + 4, 0x100010);
    m.write32(field, desc);
    m.write32(field + 4, 2);
    m.write32(field + 8, 0x8c000000 + start);
    m.write32(field + 12, 0x4000);
    m.write32(field + 16, 1);
    m.write32(field + 44, 0x42c80000);
    CHECK_FALSE(host.may_store_packet(start));
    if (!spec.config_from_descriptor)
        REQUIRE(host.configure(config, spec));
    host.observe_descriptor(desc);
    CHECK(host.may_store_packet(start));
    CHECK_FALSE(host.may_store_packet(start + 0x4000));
    const auto words = triangle(7);
    for (unsigned i = 0; i < 4; ++i) flush_ram(m, start + i * 32, words.data() + 8 * i);
    host.end_render();
    m.write32(field + 8, 0x8c008000);
    host.observe_descriptor(0xac002000);
    CHECK(host.may_store_packet(0x8000));
    CHECK_FALSE(host.may_store_packet(start + 0x3000));
    CHECK(host.may_store_packet(start));  // still deferred
    CHECK_FALSE(host.configure(0x8c000000 + start));
    REQUIRE(host.transfer(m, rig.core, start, 4) == 4);
    CHECK(m.read32(0x8c000000 + start + 4) == 7);
    CHECK_FALSE(host.may_store_packet(start));
    CHECK_FALSE(host.may_store_packet(0x8000));
    host.reset();
    m.write32(field, desc + 4);
    host.observe_descriptor(desc);
    CHECK_FALSE(host.may_store_packet(0x8000));
}

TEST_CASE("host draw: refused DMA transfers do not pin the entire record pool") {
    HostRig rig;
    auto& m = rig.sys.memory;
    HostDraw host(m, true);
    rig.core.on_first_ta_data = [] {};
    const pvr::HostStrip::Queues sq{};
    // More records than the entire pool can retain. The previous strip at
    // this address must be recyclable even without a render or a list reset.
    constexpr unsigned attempts = 512 * 128 + 1;
    unsigned n = 0;
    while (n < attempts &&
           host.submit(m, start, 0, {pcw, n, 0, 0}, sq,
                       reinterpret_cast<const std::uint8_t*>(data.data()), 16, 3) &&
           host.transfer(m, rig.core, start, 4) == 0)
        ++n;
    REQUIRE(n == attempts);
    CHECK(rig.core.ta.stream.empty());
    rig.core.on_first_ta_data = {};
    CHECK(host.transfer(m, rig.core, start, 4) == 4);
    CHECK(m.read32(0x8c000000 + start + 4) == attempts - 1);
}

TEST_CASE("host draw: a copied render list outlives slot reuse, pool rollover and shutdown") {
    pvr::HostList retained;
    constexpr Word strips = 4097;
    {
        HostRig rig;
        auto& m = rig.sys.memory;
        HostDraw host(m, true);
        REQUIRE(HostDraw::current() == &host);
        // Reuse a single guest address even within one list. Every strip must
        // retain both its original material and its own vertex data.
        auto src = data;
        pvr::HostStrip::Queues sq{};
        for (Word tag = 1; tag <= strips; ++tag) {
            src[0] = ~tag;
            REQUIRE(host.submit(m, start, 0, {pcw, tag, 0, 0}, sq,
                                reinterpret_cast<const std::uint8_t*>(src.data()), 16, 3));
            REQUIRE(host.transfer(m, rig.core, start, 4) == 4);
        }
        rig.core.on_render = [&](const auto& stream) {
            const auto* list = host.pending(stream);
            REQUIRE(list != nullptr);
            retained = *list;
        };
        rig.draw(0);
        REQUIRE(retained.size() == strips);
        rig.core.on_render = {};
        for (Word i = 0; i < 8; ++i) {
            for (Word j = 0; j < 512; ++j) {
                submit(rig, host, start, 0);
                REQUIRE(host.transfer(m, rig.core, start, 4) == 4);
            }
            rig.draw(0);
        }
        host.reset();
    }
    std::vector<Word> words(32 * strips);
    HostDraw::expand(words, retained);
    for (Word i = 0; i < strips; ++i) {
        REQUIRE(words[32 * i + 1] == i + 1);
        REQUIRE(words[32 * i + 9] == ~(i + 1));
    }
}

TEST_CASE("host draw: unrelated RAM SQ traffic closes an unfinished FIFO strip") {
    HostRig rig;
    auto& m = rig.sys.memory;
    HostDraw host(m, true);
    REQUIRE(HostDraw::current() == &host);
    const auto words = triangle(17);
    constexpr Word other = start + 0x8100;
    host.fifo_range(start, 32);
    CHECK_FALSE(host.may_store_packet(other));
    REQUIRE(host.may_store_packet(start));
    flush_ram(m, start, words.data());
    // Even though this isn't a vertex write, it interrupts the pending header.
    flush_ram(m, other, words.data() + 8);
    CHECK(m.read32(0x0c000000 + other + 4) == 1);
    CHECK_FALSE(host.may_store_packet(other));
    for (Word i = 1; i < 4; ++i) flush_ram(m, start + 32 * i, words.data() + 8 * i);
    CHECK(host.transfer(m, rig.core, start, 4) == 0);
    for (Word i = 0; i < words.size(); ++i) CHECK(m.read32(0x0c000000 + start + 4 * i) == words[i]);
}

TEST_CASE("host draw: long FIFO strips continue onto a new page and preserve the DMA copy") {
    HostRig rig;
    auto& m = rig.sys.memory;
    HostDraw host(m, true);
    REQUIRE(HostDraw::current() == &host);
    const auto bias = static_cast<Word>(reinterpret_cast<std::uintptr_t>(m.ram()) & 4095);
    const Word next = (start + 0x4000 - bias + 31) & ~31u;
    constexpr Word first = 1 + 257;  // header and vertices spanning several pages
    constexpr Word second = 5;
    const Word off = next - first * 32;
    host.fifo_range(off, 32);  // Only the header page is known in advance.
    std::vector<Word> expected((first + second) * 8);
    for (Word i = 0; i < first + second; ++i) {
        Word* packet = expected.data() + 8 * i;
        packet[0] = (i + 1 == first || i + 1 == first + second) ? 0xf0000000u : 0xe0000000u;
        if (!i)
            packet[0] = pcw;
        packet[1] = i + 1;
        packet[7] = ~i;
        flush_ram(m, off + 32 * i, packet);
    }
    REQUIRE(host.transfer(m, rig.core, off, first) == first);
    REQUIRE(host.transfer(m, rig.core, next, second) == second);
    // A non-header write on an unregistered but protected page invalidates
    // the live producer only. The already-consumed list must stay immutable.
    const Word middle = off + 128 * 32;
    REQUIRE(host.may_store_packet(middle));
    Word overwrite[8]{42, 99};
    flush_ram(m, middle, overwrite);
    CHECK(host.transfer(m, rig.core, off, first) == 0);
    CHECK(m.read32(0x0c000000 + middle + 4) == 99);
    bool rendered = false;
    rig.core.on_render = [&](const auto& stream) {
        host.require_words();
        CHECK(stream == expected);
        rendered = true;
    };
    rig.draw(0);
    CHECK(rendered);
}

TEST_CASE("host draw: RAM aliases expose deferred data and invalidate only live producers") {
    HostRig rig;
    auto& m = rig.sys.memory;
    {
        HostDraw host(m, true);
        submit(rig, host, start, 1);
        HostDraw nested(m, true);
        CHECK(HostDraw::current() == &host);
        // A read of a mirrored RAM address must fault in the entire page.
        CHECK(m.read32(0x8d000000 + start + 4) == 1);
        CHECK(host.transfer(m, rig.core, start, 4) == 0);
        submit(rig, host, start, 2);
        m.write32(0xae000000 + start + 4, 3);
        CHECK(m.read32(0x0c000000 + start + 4) == 3);
        CHECK(m.read32(0x0c000000 + start + 32) == 0xe0000000);
        CHECK(host.transfer(m, rig.core, start, 4) == 0);
        submit(rig, host, start, 4);
        CHECK(host.transfer(m, rig.core, start, 3) == 0);
        CHECK(rig.core.ta.stream.empty());
    }
    CHECK(HostDraw::current() == nullptr);
    CHECK(m.read32(0x0c000000 + start + 4) == 4);
}

TEST_CASE("host draw: packet reads and overwrites across a host page boundary") {
    HostRig rig;
    auto& m = rig.sys.memory;
    const auto bias = static_cast<Word>(reinterpret_cast<std::uintptr_t>(m.ram()) & 4095);
    const Word off = ((start - bias) & ~31u) - 32;
    HostDraw host(m, true);
    submit(rig, host, off, 9);
    Word raw[8]{};
    host.read_packet(off + 32, raw);
    CHECK(raw[0] == 0xe0000000);
    CHECK(raw[7] == 47);
    raw[2] = 123;
    REQUIRE(host.store_packet(off + 32, raw));
    CHECK(host.transfer(m, rig.core, off, 4) == 0);
    auto expected = triangle(9);
    expected[10] = 123;
    for (unsigned i = 0; i < expected.size(); ++i)
        CHECK(m.read32(0x0c000000 + off + 4 * i) == expected[i]);
}

TEST_CASE("host draw: textured strips retain their queue tails and original source values") {
    HostRig rig;
    auto& m = rig.sys.memory;
    HostDraw host(m, true);
    REQUIRE(HostDraw::current() == &host);
    pvr::HostStrip::Queues before{};
    before[0][7] = 123;
    before[1][7] = 456;
    for (unsigned stride : {24u, 28u}) {
        rig.init(0x200000);
        std::array<Word, 21> src{};
        for (unsigned i = 0; i < src.size(); ++i) src[i] = 1000 + i;
        REQUIRE(host.submit(m, start, 0, {pcw | 8, 2, 3, 4}, before,
                            reinterpret_cast<const std::uint8_t*>(src.data()), stride, 3));
        src.fill(0);
        REQUIRE(host.transfer(m, rig.core, start, 4) == 4);
        rig.core.on_render = [&](const auto& stream) {
            host.require_words();
            REQUIRE(stream.size() == 32);
            CHECK(stream[7] == 123);
            for (unsigned i = 0; i < 3; ++i) {
                const auto first = (i + 1) * 8;
                CHECK(stream[first] == (i == 2 ? 0xf0000000 : 0xe0000000));
                for (unsigned j = 0; j < stride / 4; ++j)
                    CHECK(stream[first + 1 + j] == 1000 + i * (stride / 4) + j);
                if (stride == 24)
                    CHECK(stream[first + 7] == before[(i + 1) & 1][7]);
            }
        };
        rig.draw(0x200000);
    }
}

TEST_CASE("host draw: separate header and vertex submissions keep distinct queue state") {
    HostRig rig;
    auto& m = rig.sys.memory;
    HostDraw host(m, true);
    REQUIRE(HostDraw::current() == &host);
    pvr::HostStrip::Queues sq{{{40, 41, 42, 43, 44, 45, 46, 47}, {50, 51, 52, 53, 54, 55, 56, 57}}};
    REQUIRE(host.header(start, 32, {pcw, 7, 0, 0}, sq));
    CHECK(host.transfer(m, rig.core, start, 4) == 0);
    // Another writer reused queue 1 between StartVertex and SetData.
    sq[1][4] = 99;
    sq[1][7] = 98;
    const auto* src = reinterpret_cast<const std::uint8_t*>(data.data());
    REQUIRE(host.submit_vertices(m, start + 32, 0, sq, src, 16, 3, 0xf0000000));
    REQUIRE(host.submit_vertices(m, start + 128, 32, sq, src, 16, 3, 0, false));
    CHECK(host.transfer(m, rig.core, start + 128, 3) == 0);  // no header in the TA list yet
    REQUIRE(host.transfer(m, rig.core, start, 4) == 4);
    REQUIRE(host.transfer(m, rig.core, start + 128, 3) == 3);
    CHECK(rig.core.ta.lists[0].polygons == 1);
    CHECK(rig.core.ta.lists[0].vertices == 6);
    CHECK(rig.core.reg(Core::kTaItpCurrent) == 7 * 32);
    auto expected = triangle(7);
    expected[20] = 99;
    expected[15] = expected[23] = expected[31] = 0xf0000000;
    expected.insert(expected.end(),
                    {0xe0000000, 1,  2, 3,  99,         55, 4,  98, 0xe0000000, 5,  6,  7,
                     44,         45, 8, 47, 0xf0000000, 9,  10, 11, 99,         55, 12, 98});
    rig.core.on_render = [&](const auto& stream) {
        const auto* pending = host.pending(stream);
        REQUIRE(pending != nullptr);
        REQUIRE(pending->size() == 2);
        CHECK(pending->front().strip->source == pvr::HostStrip::Source::Segmented);
        CHECK(pending->back().strip->continuation);
        CHECK(pending->back().word == 32);
        host.require_words();
        CHECK(stream == expected);
    };
    rig.draw(0);
}

TEST_CASE("host draw: packed FIFO strips share one header and survive page materialization") {
    for (const bool native_header : {false, true}) {
        CAPTURE(native_header);
        HostRig rig;
        auto& m = rig.sys.memory;
        HostDraw host(m, true);
        REQUIRE(HostDraw::current() == &host);
        auto expected = triangle(12);
        auto second = triangle(12);
        second[9] = 808;
        expected.insert(expected.end(), second.begin() + 8, second.end());
        expected.resize(64);
        expected[57] = 909;  // EOL payload, stored in the background of the same guarded page.
        CHECK_FALSE(host.store_packet(start, expected.data()));
        if (native_header) {
            pvr::HostStrip::Queues sq{};
            sq[1] = {0, 0, 0, 0, 54, 55, 56, 57};
            REQUIRE(host.header(start, 32, {pcw, 12, 0, 0}, sq));
        } else {
            host.fifo_range(start, 8 * 32);
        }
        for (unsigned i = native_header ? 1 : 0; i < 8; ++i)
            REQUIRE(host.store_packet(start + i * 32, expected.data() + i * 8));
        REQUIRE(host.transfer(m, rig.core, start, 7) == 4);
        REQUIRE(host.transfer(m, rig.core, start + 128, 3) == 3);
        // An alias may materialize RAM after DMA, before STARTRENDER consumes its sealed strips.
        for (unsigned i = 0; i < expected.size(); ++i)
            CHECK(m.read32(0x8d000000 + start + i * 4) == expected[i]);
        CHECK(host.transfer(m, rig.core, start, 7) == 0);
        m.write32(0x0c000000 + start + 4, 999);
        rig.core.write_burst(Core::kFifoBase, expected.data() + 56);
        CHECK(rig.core.ta.lists[0].polygons == 1);
        CHECK(rig.core.ta.lists[0].vertices == 6);
        CHECK(rig.core.ta.lists[0].ends == 1);
        rig.core.on_render = [&](const auto& stream) {
            const auto* pending = host.pending(stream);
            REQUIRE(pending != nullptr);
            REQUIRE(pending->size() == 2);
            using Source = pvr::HostStrip::Source;
            CHECK(pending->front().strip->source == (native_header ? Source::Kamui : Source::Fifo));
            CHECK(pending->front().strip->guest_packets == (native_header ? 3u : 4u));
            CHECK(pending->back().strip->source == Source::Fifo);
            CHECK(pending->back().strip->guest_packets == 3);
            CHECK(pending->back().strip->continuation);
            host.require_words();
            CHECK(stream == expected);
        };
        rig.draw(0);
    }
}

TEST_CASE("host draw: an interrupted header remains readable and cannot claim later vertices") {
    HostRig rig;
    auto& m = rig.sys.memory;
    HostDraw host(m, true);
    REQUIRE(HostDraw::current() == &host);
    pvr::HostStrip::Queues sq{};
    REQUIRE(host.header(start, 0, {pcw, 123, 0, 0}, sq));
    CHECK(m.read32(0x8c000000 + start + 4) == 123);
    m.write32(0x0c000000 + start + 4, 456);
    CHECK_FALSE(host.submit_vertices(m, start + 32, 32, sq,
                                     reinterpret_cast<const std::uint8_t*>(data.data()), 16, 3, 0));
    CHECK(host.transfer(m, rig.core, start, 4) == 0);
    CHECK(rig.core.ta.stream.empty());
    CHECK(m.read32(0x8c000000 + start + 4) == 456);
}

TEST_CASE("host draw: CH2 preemption sees one latched packet and no speculative lookahead") {
    HostRig rig;
    auto& m = rig.sys.memory;
    sh4::Dmac dmac(m);
    holly::SysBlock sb(dmac, rig.sys.holly, m, rig.core);
    m.map_p4(sh4::Dmac::kBase, sh4::Dmac::kEnd, &dmac);
    m.map_mmio(holly::SysBlock::kBase, holly::SysBlock::kEnd, &sb);
    HostDraw host(m, true);
    submit(rig, host, start, 8);
    unsigned calls = 0;
    rig.core.on_first_ta_data = [&] {
        ++calls;
        CHECK(rig.core.ta.stream.empty());
        CHECK(rig.core.reg(Core::kTaItpCurrent) == 0);
        m.write32(0x8c000000 + start, 0);
        m.write32(0x8c000000 + start + 36, 27);
    };
    auto dma = [&] {
        m.write32(0xffa00020, 0x0d000000 + start);
        m.write32(0xffa00028, 5);
        m.write32(0xffa0002c, 0x1201);
        m.write32(0xffa00040, 0x8201);
        m.write32(0xa05f6800, Core::kFifoBase);
        m.write32(0xa05f6804, 5 * 32);
        m.write32(0xa05f6808, 1);
    };
    dma();
    CHECK(calls == 1);
    auto expected = triangle(8);
    expected[9] = 27;
    expected.resize(40);
    CHECK(rig.core.ta.stream == expected);
    submit(rig, host, start, 10);
    dma();
    CHECK(calls == 1);
    CHECK(rig.core.ta.stream.size() == 80);
    CHECK(rig.core.ta.chunks == 10);
    CHECK(rig.core.ta.lists[0].vertices == 6);
    CHECK(rig.core.ta.lists[0].polygons == 2);
    CHECK(rig.core.ta.lists[0].ends == 2);
    CHECK(rig.core.reg(Core::kTaItpCurrent) == 320);
    CHECK(rig.sys.holly.raised(holly::Irq::Ch2Dma));
    CHECK(rig.sys.holly.raised(holly::Irq::OpaqueDone));
    auto second = triangle(10);
    expected.insert(expected.end(), second.begin(), second.end());
    expected.resize(80);
    rig.core.on_render = [&](const auto& stream) {
        auto* pending = host.pending(stream);
        REQUIRE(pending != nullptr);
        REQUIRE(pending->size() == 1);
        CHECK(pending->front().word == 40);
        host.require_words();
        CHECK(stream == expected);
    };
    rig.draw(0);
    CHECK(host.pending(rig.core.ta.stream) == nullptr);
}

TEST_CASE("host draw: refuse mixed lists and a pending second half without advancing TA") {
    HostRig rig;
    HostDraw host(rig.sys.memory, true);
    REQUIRE(HostDraw::current() == &host);
    CHECK_FALSE(rig.core.write_native(0x81000000, 3));
    CHECK_FALSE(rig.core.write_native(0x8000002c, 3));
    CHECK_FALSE(rig.core.write_native(0x80000018, 3));
    Word header[8]{0x8000002c};
    rig.core.write_burst(Core::kFifoBase, header);
    CHECK_FALSE(rig.core.write_native(pcw, 3));
    CHECK(rig.core.reg(Core::kTaItpCurrent) == 32);
    rig.core.write_burst(Core::kFifoBase, header);
    CHECK_FALSE(rig.core.write_native(0x82000000, 3));
    CHECK(rig.core.ta.chunks == 2);
    CHECK(rig.core.ta.stream.size() == 16);
}

TEST_CASE("host draw: ISP fallback and checkpoint keep separate copies after SQ reuse") {
    HostRig rig;
    HostDraw host(rig.sys.memory, true);
    for (Word tag : {15u, 16u}) {
        rig.init(0x100000);
        submit(rig, host, start, tag);
        REQUIRE(host.transfer(rig.sys.memory, rig.core, start, 4) == 4);
    }
    Checkpoint slot;
    rig.core.capture(slot);
    CHECK(rig.core.ta.stream == std::vector<Word>(32));
    for (unsigned pass = 0; pass < 2; ++pass) {
        if (pass) {
            Checkpoint reload(slot.image());
            rig.core.capture(reload);
            reload.restore();
        }
        unsigned calls = 0;
        rig.core.on_render = [&](const auto& stream) {
            auto* pending = host.pending(stream);
            REQUIRE(pending != nullptr);
            CHECK(pending->size() == (pass ? 0 : 1));
            host.require_words();
            CHECK(stream == triangle(calls ? 15 : 16));
            ++calls;
        };
        rig.draw(0x200000);  // unmatched PARAM_BASE consumes only the current list
        rig.draw(0x100000);  // older list at the same ISP must still be intact
        CHECK(calls == 2);
    }
}
#endif
}  // namespace
