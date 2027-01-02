#include <bit>
#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/pvr/draw_trace.h"

#include "doctest.h"
#include "native/ninja/draw.h"
#include "native/sdk.h"

namespace {

using dream::mem::DcMemory;
using namespace dream::native::ninja;
using dream::native::timing::Path;
using dream::sh4::Ctx;

constexpr VertexBindings kLayout{0x8c001000, 0x8c001004, 0x8c001008};
constexpr unsigned kFlags = 0x8c00100c;
constexpr unsigned kContext = 0x8c001100;
constexpr unsigned kLists = 0x8c001200;
constexpr unsigned kQueue = 0xe00000e0;
constexpr unsigned kOutput = 0x0c0000e0;
constexpr unsigned kParams = 0x8c001300;
constexpr unsigned kCursor = 0x8c001400;
constexpr unsigned kInput = 0x8c004000;
constexpr unsigned kContinue = 0xe0000000;
constexpr unsigned kEnd = 0xf0000000;

// Synthetic costs deliberately distinguish the branch paths.
constexpr Path kHead{32}, kTail{7}, kColor{9, 1, 2, 1, 4, 1, 5, 6, 7};
constexpr Path kStrip{9, 4, 5, 1, 1, 5, 5, 4};
constexpr Path kStart{7, 2, 11, 9, 5, 8, 3, 6};
constexpr Path kDirect{7, 2, 11, 9, 5, 8, 3, 6, 4, 2, 5, 7, 8};
constexpr DrawBindings kDraw{kLayout, kFlags, kCursor};
constexpr DrawCalls kCalls{kColor, 14, 19, 23, 27, 8};
constexpr unsigned kEntry = 0x8c080000;

Ctx setup(DcMemory& m, unsigned input_words = 32) {
    Ctx c{};
    for (unsigned i = 0; i < 16; ++i) c.r[i] = 300 + i;
    c.fr[7] = std::bit_cast<float>(0x80808080u);
    c.fr[8] = std::bit_cast<float>(0x7fc12345u);
    c.r[15] = 0x8c006000;
    c.pr = 0x8c500000;
    c.cycles = 100;
    c.next_event = 2000;
    m.write32(kLayout.context, kContext);
    m.write32(kLayout.lists, kLists);
    m.write32(kLists, kQueue);
    m.write32(kLists + 8, kQueue + 32);
    for (unsigned i = 0; i < 4; ++i) m.write32(kContext + 4 * i, 0xaaaabb00 + i);
    for (unsigned i = 0; i < 2; ++i) {
        m.set_qacr(i, 12);
        for (unsigned j = 0; j < 8; ++j)
            m.sq_write32(kQueue + i * 32 + j * 4, 0xbad00000u + 16 * i + j);
    }
    m.write32(kParams, kContinue);
    m.write32(kParams + 4, kEnd);
    m.write32(kParams + 8, kCursor);
    m.write32(kCursor, kQueue);
    for (unsigned i = 0; i < input_words; ++i) m.write32(kInput + i * 4, 0x7f801000 + i);
    return c;
}

TEST_CASE("Ninja contiguous output matches individual PREFs including aliases and both queues") {
    using Trace = dream::pvr::DrawTrace;
    DcMemory scalar, native;
    for (auto format : {Strip::Polygon, Strip::TextureEx, Strip::TextureHEx}) {
        for (bool segmented : {false, true}) {
            for (unsigned n : {3u, 4u, 11u, 15u, 16u}) {
                for (bool alias : {false, true}) {
                    CAPTURE(format);
                    CAPTURE(segmented);
                    CAPTURE(n);
                    CAPTURE(alias);
                    auto init = [&](DcMemory& m) {
                        auto c = setup(m, 120);
                        if (alias)
                            for (unsigned i = 0; i < 120; ++i)
                                m.write32(kOutput - 16 + 4 * i, m.read32(kInput + 4 * i));
                        c.r[4] = alias ? kOutput - 16 : kInput;
                        c.r[5] = n;
                        c.r[6] = 0;
                        return c;
                    };
                    const auto run = [&](Ctx& c, DcMemory& m) {
                        return segmented ? set_data_2d(c, m, kStrip, kParams, format)
                                         : draw_strip(c, m, kDirect, kCalls, kDraw, kEntry, format);
                    };
                    auto a = init(scalar), b = init(native);
                    REQUIRE(run(a, scalar));
                    {
                        Trace trace([](void*, Trace::Event, std::span<const unsigned>,
                                       std::span<const std::byte>) noexcept {},
                                    nullptr, true);
                        trace.policy(Trace::Policy::Ninja);
                        REQUIRE(run(b, native));
                        if (Trace::current()) {
                            CHECK(trace.bulk.sq_packets == n);
                            CHECK(trace.bulk.sq_runs == 1);
                        }
                    }
                    CHECK(std::memcmp(&a, &b, sizeof a) == 0);
                    // Keep the readback outside even a header plus 16 vertices.
                    for (unsigned i = 0; i < 2; ++i) {
                        scalar.sq_flush(kQueue + 1024 + i * 32);
                        native.sq_flush(kQueue + 1024 + i * 32);
                    }
                    CHECK(std::memcmp(scalar.ram(), native.ram(), 0x6100) == 0);
                }
            }
        }
    }
}

TEST_CASE("Ninja prepares a single packet sequence only for stable whole texture calls") {
    using Trace = dream::pvr::DrawTrace;
    struct Capture {
        unsigned calls = 0, queue = 0, stride = 0;
        std::array<unsigned, 32> data{};
    } seen;
    DcMemory m;
    auto c = setup(m);
    c.r[4] = kInput;
    c.r[5] = 4;
    c.r[6] = 0;
    auto format = Strip::TextureHEx;
    bool packed = true, eligible = true;
    SUBCASE("TextureEx retains the previous offset lane on the guest only") {
        format = Strip::TextureEx;
    }
    SUBCASE("TextureHEx carries both colours") {}
    SUBCASE("aliased SQ output") {
        c.r[4] = kOutput + 32;
        packed = false;
    }
    SUBCASE("aliased stack through a RAM mirror") {
        c.r[4] = (c.r[15] - 16) ^ 0x20000000u;
        packed = false;
    }
    SUBCASE("aliased active-list cell") {
        c.r[4] = kLayout.active;
        packed = false;
    }
    SUBCASE("aliased colour context") {
        c.r[4] = kContext;
        packed = false;
    }
    SUBCASE("AOT handles the draw after a budget miss") {
        c.next_event = c.cycles + 1;
        packed = eligible = false;
    }
    Trace trace(
        [](void* raw, Trace::Event tag, std::span<const unsigned> meta,
           std::span<const std::byte> data) noexcept {
            if (tag != Trace::Inputs || meta.size() != 3)
                return;
            auto& out = *static_cast<Capture*>(raw);
            ++out.calls;
            out.queue = meta[0];
            out.stride = meta[1];
            if (data.size() == sizeof(out.data))
                std::memcpy(out.data.data(), data.data(), data.size());
        },
        &seen, true);
    trace.policy(Trace::Policy::Ninja);
    if (!Trace::current())
        return;
    CHECK(draw_strip(c, m, kDirect, kCalls, kDraw, kEntry, format) == eligible);
    CHECK(seen.calls == 1);
    CHECK(seen.queue == kQueue);
    CHECK(seen.stride == (packed ? 32u : 28u));
    if (!packed)
        return;
    REQUIRE(trace.bulk.sq_runs == 1);
    const unsigned fields = format == Strip::TextureHEx ? 7 : 6;
    for (unsigned i = 0; i < 4; ++i) {
        CHECK(seen.data[i * 8] == (i == 3 ? kEnd : kContinue));
        for (unsigned j = 0; j <= fields; ++j)
            CHECK(seen.data[i * 8 + j] == m.read32(kOutput + (i + 1) * 32 + j * 4));
        if (fields == 6) {
            CHECK(seen.data[i * 8 + 7] == 0);
            CHECK(m.read32(kOutput + (i + 1) * 32 + 28) != 0);
        }
    }
}

TEST_CASE("Vertex begin and end keep separate opaque and translucent list cursors") {
    DcMemory m;
    for (const auto kind :
         {Header::Solid, Header::Texture, Header::SolidTranslucent, Header::TextureTranslucent}) {
        const bool alpha = kind == Header::SolidTranslucent || kind == Header::TextureTranslucent;
        const bool texture = kind == Header::Texture || kind == Header::TextureTranslucent;
        const auto cursor = kLists + (alpha ? 8 : 0);
        const auto dest = kOutput + (alpha ? 32 : 0);
        auto c = setup(m);
        auto expected = c;
        REQUIRE(start_vertex(c, m, kHead, kLayout, kind));
        expected.r[0] = expected.r[4] = kQueue + (alpha ? 64 : 32);
        expected.r[5] = kLayout.context;
        expected.r[6] = kLayout.lists;
        expected.r[2] = alpha ? kLayout.active : 0x03efffffu;
        expected.r[3] = alpha ? cursor : 0x20000000u;
        if (!alpha)
            expected.r[1] = cursor;
        expected.cycles += kHead.total();
        CHECK(std::memcmp(&c, &expected, sizeof(c)) == 0);
        CHECK(m.read32(kLayout.active) == cursor);
        CHECK(m.read32(cursor) == expected.r[0] - 32);
        for (unsigned j = 0; j < 8; ++j) {
            auto word = j < (texture ? 4u : 3u) ? m.read32(kContext + j * 4)
                                                : 0xbad00000u + (alpha ? 16 : 0) + j;
            if (j == 2 && !alpha)
                word = (word & 0x03efffffu) | 0x20000000;
            CHECK(m.read32(dest + j * 4) == word);
        }
        REQUIRE(end_vertex(c, m, kTail, kLayout.active));
        CHECK(m.read32(cursor) == c.r[4]);
        CHECK(c.r[2] == kLayout.active);
        CHECK(c.r[3] == cursor);
        CHECK(c.cycles == expected.cycles + kTail.total());
    }
}

TEST_CASE("Vertex header observes a list pointer replaced through the SQ output mirror") {
    DcMemory m;
    auto c = setup(m);
    auto layout = kLayout;
    layout.lists = 0x8c0000e0;
    m.write32(layout.lists, kLists);
    REQUIRE(start_vertex(c, m, kHead, layout, Header::Texture));
    CHECK(c.r[1] == m.read32(kContext));
    CHECK(m.read32(kLayout.active) == c.r[1]);
}

TEST_CASE("Color selection preserves all four branch paths and the saved stack word") {
    DcMemory m;
    struct Case {
        unsigned flags, mode, t, cost;
        bool set;
    };
    for (const auto& item :
         {Case{0x1400, 0x00100008, 0, 22, true}, Case{0, 0x0200008a, 1, 25, false},
          Case{0x1000, 0x00100080, 0, 29, false}, Case{0x1000, 0x01, 1, 27, true}}) {
        auto c = setup(m);
        m.write32(kFlags, item.flags);
        c.r[4] = item.mode;
        c.next_event = c.cycles + item.cost;
        const auto before = c;
        CHECK_FALSE(set_color_mode(c, m, kColor, kLayout.context, kFlags));
        CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
        CHECK(m.read32(c.r[15] - 4) == 0);
        ++c.next_event;
        REQUIRE(set_color_mode(c, m, kColor, kLayout.context, kFlags));
        CHECK(c.cycles == before.cycles + item.cost);
        CHECK(c.r[0] == ((item.flags & 0x400) ? before.r[0] : 0x1000u));
        CHECK(c.r[1] == (item.set ? 0x80u : kFlags));
        CHECK(c.t == item.t);
        CHECK(c.r[2] == kContext);
        CHECK(c.r[3] == kContext);
        CHECK(c.r[5] ==
              ((0xaaaabb00u & 0xfdffff00u) | (item.mode & 0x0200007fu) | (item.set ? 0x80u : 0u)));
        CHECK(c.r[6] == ((0xaaaabb02u & 0xffefffffu) | (item.mode & 0x00100000u)));
        CHECK(c.r[7] == kLayout.context);
        CHECK(m.read32(kContext) == c.r[5]);
        CHECK(m.read32(kContext + 8) == c.r[6]);
        CHECK(m.read32(kContext + 24) == item.mode);
        CHECK(c.r[14] == before.r[14]);
        CHECK(c.r[15] == before.r[15]);
        CHECK(m.read32(c.r[15] - 4) == before.r[14]);
        m.write32(c.r[15] - 4, 0);
    }
}

TEST_CASE("SetData submits one strip per call and charges taken edges only on repeats") {
    DcMemory m;
    for (auto format : {Strip::Polygon, Strip::TextureEx, Strip::TextureHEx}) {
        auto c = setup(m);
        const bool poly = format == Strip::Polygon;
        const unsigned width = poly ? 4 : format == Strip::TextureEx ? 6 : 7;
        unsigned done = 0;
        for (auto count : {4u, 3u, 2u}) {
            c.r[4] = kInput;
            c.r[5] = count;
            const auto ticks = 9 + 10 * (count - 1) + (count - 2) + 14;
            c.next_event = c.cycles + ticks + 1;
            auto expected = c;
            REQUIRE(set_data_2d(c, m, kStrip, kParams, format));
            expected.cycles += ticks;
            expected.r[0] = kCursor;
            expected.r[1] = kQueue + (done + count) * 32;
            expected.r[4] = kInput + 4 * width * count;
            expected.r[5] = 0;
            expected.t = 1;
            expected.fr[0] = std::bit_cast<float>(kEnd);
            if (poly)
                expected.fr[5] = std::bit_cast<float>(kEnd);
            else
                CHECK(m.read32(c.r[15] - 4) == 0x7fc12345);
            for (unsigned i = 0; i < width; ++i)
                expected.fr[1 + i] =
                    std::bit_cast<float>(m.read32(kInput + 4 * ((count - 1) * width + i)));
            CHECK(std::memcmp(&c, &expected, sizeof(c)) == 0);
            CHECK(m.read32(kCursor) == c.r[1]);
            for (unsigned i = 0; i < count; ++i) {
                auto out = kOutput + 32 * (done + i);
                CHECK(m.read32(out) == (i + 1 == count ? kEnd : kContinue));
                for (unsigned j = 0; j < width; ++j) {
                    const unsigned slot = poly && j == 3 ? 6 : j + 1;
                    CHECK(m.read32(out + slot * 4) == m.read32(kInput + 4 * (i * width + j)));
                }
                if (poly) {
                    const auto retained = 0xbad00000u + 16 * ((done + i) & 1);
                    CHECK(m.read32(out + 16) == retained + 4);
                    CHECK(m.read32(out + 20) == retained + 5);
                    CHECK(m.read32(out + 28) == kEnd);
                }
                if (width == 6)
                    CHECK(m.read32(out + 28) == 0x80808080);
            }
            done += count;
        }
    }
}

TEST_CASE("Draw fallbacks leave the stack, cursor, packet and CPU untouched") {
    DcMemory m;
    auto c = setup(m);
    c.r[4] = kInput;
    c.r[5] = 4;
    for (unsigned remaining = 0; remaining <= 55; ++remaining) {
        c.next_event = c.cycles + remaining;
        const auto before = c;
        Fallback why{};
        CHECK_FALSE(set_data_2d(c, m, kStrip, kParams, Strip::TextureEx, &why));
        CHECK(why == Fallback::Budget);
        CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
        if (remaining <= kHead.total())
            CHECK_FALSE(start_vertex(c, m, kHead, kLayout, Header::Texture));
        if (remaining <= kTail.total())
            CHECK_FALSE(end_vertex(c, m, kTail, kLayout.active));
    }
    c.next_event += 1000;
    m.set_qacr(0, 0);
    CHECK_FALSE(set_data_2d(c, m, kStrip, kParams, Strip::TextureEx));
    CHECK_FALSE(start_vertex(c, m, kHead, kLayout, Header::TextureTranslucent));
    m.set_qacr(0, 12);
    c.fpscr = dream::sh4::FPSCR_SZ;
    CHECK_FALSE(set_data_2d(c, m, kStrip, kParams, Strip::TextureHEx));
    c.fpscr = 0;
    c.r[5] = 1;
    CHECK_FALSE(set_data_2d(c, m, kStrip, kParams, Strip::TextureHEx));
    c.r[5] = 4;
    m.hash_writes = true;
    CHECK_FALSE(set_data_2d(c, m, kStrip, kParams, Strip::Polygon));
    CHECK_FALSE(start_vertex(c, m, kHead, kLayout, Header::Texture));
    CHECK_FALSE(end_vertex(c, m, kTail, kLayout.active));
    CHECK_FALSE(set_color_mode(c, m, kColor, kLayout.context, kFlags));
    m.hash_writes = false;
    CHECK(m.read32(c.r[15] - 4) == 0);
    CHECK(m.read32(kCursor) == kQueue);
    CHECK(m.read32(kOutput) == 0);
    CHECK(m.read32(kLayout.active) == 0);
}

TEST_CASE("A 2D batch publishes its list address once across several independent strips") {
    DcMemory m;
    for (auto format : {Strip::Polygon, Strip::TextureEx, Strip::TextureHEx}) {
        for (bool alpha : {false, true}) {
            auto c = setup(m);
            c.r[4] = alpha;
            const auto before = c;
            const auto list = kLists + (alpha ? 8 : 0);
            const auto first = kQueue + (alpha ? 32 : 0);
            const auto header = format == Strip::Polygon ? (alpha ? 19 : 14) : (alpha ? 27 : 23);
            const auto cost = (alpha ? 38 : 26) + 25 + header;
            c.next_event = c.cycles + cost;
            CHECK_FALSE(start_2d(c, m, kStart, kCalls, kDraw, kEntry, format));
            CHECK(m.read32(kCursor) == kQueue);
            c.next_event += 500;
            REQUIRE(start_2d(c, m, kStart, kCalls, kDraw, kEntry, format));
            CHECK(c.pc == kEntry + (alpha ? 0x10 : 0x22));
            CHECK(c.cycles == before.cycles + cost);
            CHECK(c.pr == before.pr);
            CHECK(c.r[15] == before.r[15]);
            CHECK(m.read32(c.r[15] - 4) == c.pr);
            CHECK(m.read32(c.r[15] - 8) == c.r[14]);
            CHECK(m.read32(kCursor) == first + 32);
            CHECK(m.read32(kLayout.active) == list);
            CHECK(m.read32(kLists + (alpha ? 8 : 0)) == first);
            if (!alpha && format == Strip::TextureHEx)
                CHECK(m.read32(kContext + 24) == 0x0008000e);
            for (unsigned n : {4u, 3u}) {
                c.r[4] = kInput;
                c.r[5] = n;
                REQUIRE(set_data_2d(c, m, kStrip, kParams, format));
                CHECK(m.read32(list) == first);
                CHECK(m.read32((m.read32(kCursor) & 0xffffffu) + 0x0c000000 - 32) == kEnd);
            }
            c.next_event = c.cycles + 15;
            const auto pre_end = c;
            CHECK_FALSE(end_2d(c, m, kTail, kCalls, kDraw, kEntry));
            CHECK(std::memcmp(&c, &pre_end, sizeof(c)) == 0);
            ++c.next_event;
            REQUIRE(end_2d(c, m, kTail, kCalls, kDraw, kEntry));
            CHECK(c.pc == kEntry + 4);
            CHECK(c.cycles == pre_end.cycles + 15);
            CHECK(m.read32(list) == first + 8 * 32);
            CHECK(m.read32(kCursor) == c.r[4]);
        }
    }
}

TEST_CASE("Immediate strips include all child costs, preserved registers and stack writes") {
    DcMemory m;
    for (auto format : {Strip::Polygon, Strip::TextureEx, Strip::TextureHEx}) {
        const bool poly = format == Strip::Polygon;
        const bool hex = format == Strip::TextureHEx;
        const auto stride = poly ? 16u : hex ? 28u : 24u;
        for (bool alpha : {false, true}) {
            for (unsigned n : {3u, 4u, 5u, 8u, 12u, 33u}) {
                auto c = setup(m, n * stride / 4);
                c.r[4] = kInput;
                c.r[5] = n;
                c.r[6] = alpha;
                const auto header = poly ? (alpha ? 19 : 14) : (alpha ? 27 : 23);
                const auto start = (alpha ? 38 : 26) + 25 + header;
                const auto cost = start + 4 * n + 2 + 5 * (n - 1) + 7 + 8 + 8;
                c.next_event = c.cycles + cost;
                const auto before = c;
                const auto list = kLists + (alpha ? 8 : 0);
                const auto first = m.read32(list);
                Fallback why{};
                CHECK_FALSE(draw_strip(c, m, kDirect, kCalls, kDraw, kEntry, format, &why));
                CHECK(why == Fallback::Budget);
                CHECK(std::memcmp(&c, &before, sizeof(c)) == 0);
                CHECK(m.read32(list) == first);
                ++c.next_event;
                REQUIRE(draw_strip(c, m, kDirect, kCalls, kDraw, kEntry, format));
                CHECK(c.pc == kEntry + (poly ? 0x84 : hex ? 0x7a : 0x8e));
                CHECK(c.cycles == before.cycles + cost);
                CHECK(c.t == 1);
                CHECK(c.pr == before.pr);
                CHECK(c.r[0] == first + (n + 1) * 32);
                CHECK(c.r[1] == 0);
                CHECK(c.r[2] == kLayout.active);
                CHECK(c.r[3] == list);
                CHECK(c.r[4] == c.r[0]);
                for (unsigned j = 5; j < 8; ++j)
                    CHECK(c.r[j] == m.read32(kInput + stride * (n - 1) + 4 * (j - 4)));
                for (unsigned j = 8; j < 16; ++j) CHECK(c.r[j] == before.r[j]);
                CHECK(m.read32(list) == c.r[0]);
                CHECK(m.read32(kCursor) == kQueue);
                CHECK(m.read32(kContext + 24) ==
                      ((alpha || hex ? 0x02100000u : 0x00080000u) | (poly  ? 2
                                                                     : hex ? 14
                                                                           : 10)));
                const auto stack = c.r[15] - (poly ? 16 : hex ? 28 : 24);
                CHECK(m.read32(stack) == c.r[14]);
                CHECK(m.read32(stack + 4) == n);
                CHECK(m.read32(stack + 8) == kInput);
                CHECK(m.read32(c.r[15] - (format == Strip::TextureEx ? 12 : 4)) == c.pr);
                const auto dest = kOutput + (alpha ? 32 : 0);
                for (unsigned i = 1; i <= n; ++i) {
                    const auto packet = dest + 32 * i;
                    CHECK(m.read32(packet) == (i == n ? kEnd : kContinue));
                    for (unsigned j = 0; j < stride / 4; ++j) {
                        const unsigned slot = poly && j == 3 ? 6 : j + 1;
                        CHECK(m.read32(packet + slot * 4) ==
                              m.read32(kInput + stride * (i - 1) + 4 * j));
                    }
                }
            }
        }
    }
}

TEST_CASE("A missing callee charge cannot shorten a strip or its finalizer") {
    DcMemory m;
    auto c = setup(m);
    c.r[4] = kInput;
    c.r[5] = 4;
    c.r[6] = 0;
    const auto before = c;
    auto calls = kCalls;
    Fallback why{};
    calls.texture = 0;
    CHECK_FALSE(draw_strip(c, m, kDirect, calls, kDraw, kEntry, Strip::TextureEx, &why));
    CHECK(why == Fallback::Arguments);
    calls = kCalls;
    calls.end = 0;
    CHECK_FALSE(draw_strip(c, m, kDirect, calls, kDraw, kEntry, Strip::TextureEx, &why));
    CHECK(why == Fallback::Arguments);
    CHECK_FALSE(end_2d(c, m, kTail, calls, kDraw, kEntry, &why));
    CHECK(why == Fallback::Arguments);
    CHECK(c.cycles == before.cycles);
    CHECK(c.r[15] == before.r[15]);
}

TEST_CASE("Immediate strips reject invalid lengths and a source spanning RAM mirrors") {
    DcMemory m;
    auto c = setup(m);
    c.r[6] = 0;
    const auto reject = [&](unsigned input, unsigned n, Fallback expected) {
        c.r[4] = input;
        c.r[5] = n;
        const auto original = c;
        Fallback why{};
        CHECK_FALSE(draw_strip(c, m, kDirect, kCalls, kDraw, kEntry, Strip::TextureHEx, &why));
        CHECK(why == expected);
        CHECK(std::memcmp(&c, &original, sizeof(c)) == 0);
    };
    for (const auto n : {0u, 1u, 2u, DcMemory::kRamSize / 32 + 1u, UINT32_MAX})
        reject(kInput, n, Fallback::Arguments);
    reject(0x8d000000u - 12 * 28 + 4, 12, Fallback::Source);
    CHECK(m.read32(kLists) == kQueue);
    CHECK(m.read32(kOutput) == 0);
    CHECK(m.read32(c.r[15] - 4) == 0);
}

TEST_CASE("Whole-strip preflight rejects stack and list aliases even on the final PREF") {
    DcMemory m;
    auto c = setup(m);
    auto draw = kDraw;
    draw.vertex.active = 0x8c003008;  // Keep it in a separate SQ packet from lists.
    c.r[4] = kInput;
    c.r[6] = 0;
    for (unsigned n : {4u, 33u}) {
        c.r[5] = n;
        for (const auto dest : {c.r[15] - 32, draw.vertex.active & ~31u, kLayout.lists & ~31u}) {
            const auto queue = 0xe0000000u + (dest & 0xffffffu) - n * 32;
            m.write32(kLists, queue);
            const auto original = c;
            Fallback why{};
            CHECK_FALSE(draw_strip(c, m, kDirect, kCalls, draw, kEntry, Strip::TextureEx, &why));
            CHECK(why == Fallback::Destination);
            CHECK(std::memcmp(&c, &original, sizeof(c)) == 0);
            CHECK(m.read32(kLists) == queue);
            CHECK(m.read32(dest - n * 32) == 0);
            CHECK(m.read32(kContext + 24) == 0);
            CHECK(m.read32(c.r[15] - 4) == 0);
            CHECK(m.read32(draw.vertex.active) == 0);
        }
    }
}

}  // namespace
