#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <span>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <filesystem>

#include <windows.h>
#endif

#include "dream/runtime/checkpoint.h"
#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/pvr/core.h"
#include "dream/runtime/pvr/draw_trace.h"
#include "dream/runtime/system.h"

#include "doctest.h"
#include "native/graphics.h"
#include "native/ninja/draw3d.h"

namespace {
using dream::mem::DcMemory;
using dream::native::ninja::Fallback;
using namespace dream::native::sdk;
using dream::pvr::DrawTrace;
using Word = std::uint32_t;

constexpr std::array<Word, 1> kSites{25};
constexpr Word kSource = 0x8c004000;

TEST_CASE("CH2 consumes exactly the marked RAM range even at bit and mirror boundaries") {
    constexpr Word q = 0xe0000020, slots = 1u << 19;
    struct Seen {
        unsigned packets = 0;
        bool owned = true;
    } seen;
    DrawTrace t(
        [](void* user, DrawTrace::Event tag, std::span<const Word> m,
           std::span<const std::byte> bytes) noexcept {
            if (tag != DrawTrace::KamuiList)
                return;
            auto& s = *static_cast<Seen*>(user);
            const auto count = static_cast<Word>(bytes.size() / 32);
            s.packets += count;
            s.owned &= DrawTrace::current()->owned_run(m[1], count);
        },
        &seen, true);
    t.policy(DrawTrace::Policy::Ninja);
    std::array<Word, 256 * 8> ram{};
    CHECK_FALSE(t.owned_run(0, 0));
    CHECK_FALSE(t.owned_run(slots, 1));
    CHECK_FALSE(t.owned_run(slots - 1, ~0u));
    for (Word i = 0; i < 64; ++i) {
        for (Word n : {3u, 4u, 15u, 31u, 32u, 33u, 63u, 64u, 65u, 129u}) {
            t.clear_cursor();
            t.event(DrawTrace::Destination, {q, n + 2});
            {
                DrawTrace::Strip strip(reinterpret_cast<const std::uint8_t*>(ram.data()), q, n + 2);
                REQUIRE(t.reserve_run(i * 32, q, n + 2));
            }
            REQUIRE(t.owned_run(i, n + 2));
            REQUIRE_FALSE(t.owned_run(i, n + 3));
            seen = {};
            t.begin_transfer();
            t.transfer(0, 0x0c000000 + (i + 1) * 32, n, std::span{ram}.first(n * 8));
            REQUIRE(seen.owned);
            REQUIRE(seen.packets == n);
            REQUIRE(t.owned(i));
            REQUIRE(t.owned(i + n + 1));
            REQUIRE_FALSE(t.owned_run(i, n + 2));
            for (Word k = 1; k <= n; ++k) REQUIRE_FALSE(t.owned(i + k));
        }
    }
    t.clear_cursor();
    t.event(DrawTrace::Destination, {q, 4});
    for (Word i = 0; i < 4; ++i) t.store(((slots - 2 + i) % slots) * 32, q + i * 32, ram.data());
    DrawTrace::Cursor cursor;
    cursor.save(t);
    seen = {};
    t.begin_transfer();
    t.transfer(0, 0x0cffffe0, 2, std::span{ram}.first(16));
    CHECK(seen.owned);
    CHECK(seen.packets == 2);
    CHECK(t.owned(slots - 2));
    CHECK_FALSE(t.owned(slots - 1));
    CHECK_FALSE(t.owned(0));
    CHECK(t.owned(1));
    cursor.restore(t);
    CHECK(t.owned_run(slots - 2, 2));
    CHECK(t.owned_run(0, 2));
}

TEST_CASE("A failing Ninja observer can revoke a cursor while receiving a store") {
    constexpr Word q = 0xe0000020;
    std::array<Word, 32> ram{};
    DrawTrace trace(
        [](void*, DrawTrace::Event tag, std::span<const Word>,
           std::span<const std::byte>) noexcept {
            if (tag == DrawTrace::Store)
                DrawTrace::current()->clear_cursor();
        },
        nullptr, true);
    trace.policy(DrawTrace::Policy::Ninja);
    trace.event(DrawTrace::Destination, {q, 3u});
    SUBCASE("single store") {
        trace.store(0, q, ram.data());
    }
    SUBCASE("a physical remap split the pending strip") {
        DrawTrace::Strip strip(reinterpret_cast<const std::uint8_t*>(ram.data()), q, 3);
        trace.store(0, q, ram.data());
        trace.store(64, q + 32, ram.data());
        strip.finish();
    }
    CHECK_FALSE(trace.owned(0));
    CHECK_FALSE(trace.owned(2));
}

// Check the on-disk format independently of the writer, including the terminal record.
struct TraceFile {
    std::FILE* file = nullptr;

    TraceFile() {
        // Windows tmpfile may try the volume root, which is normally read-only.
#ifdef _WIN32
        wchar_t path[MAX_PATH]{};
        REQUIRE(GetTempFileNameW(std::filesystem::temp_directory_path().c_str(), L"aw3", 0, path));
#ifdef _MSC_VER
        REQUIRE(_wfopen_s(&file, path, L"w+bTD") == 0);
#else
        file = _wfopen(path, L"w+bTD");
#endif
#else
        file = std::tmpfile();
#endif
        REQUIRE(file != nullptr);
    }
    TraceFile(const TraceFile&) = delete;
    TraceFile& operator=(const TraceFile&) = delete;
    ~TraceFile() { std::fclose(file); }

    void rewind() const {
        std::rewind(file);
        char magic[8];
        REQUIRE(std::fread(magic, 1, sizeof magic, file) == sizeof magic);
        REQUIRE(std::memcmp(magic, "AW3B0001", sizeof magic) == 0);
    }

    Word word() const {
        Word value = 0;
        REQUIRE(std::fread(&value, sizeof value, 1, file) == 1);
        return value;
    }

    void expect(Word tag, std::initializer_list<Word> words) const {
        const auto header = word();
        REQUIRE((header & 0xffu) == tag);
        REQUIRE((header >> 8) == words.size());
        for (const auto expected : words) {
            const auto actual = word();
            CHECK(actual == expected);
        }
    }

    void finish() const {
        expect(13, {});
        CHECK(std::fgetc(file) == EOF);
        CHECK(std::feof(file) != 0);
    }
};

TEST_CASE("Projected records preserve scratch word order, alpha cursor and clip status") {
    using namespace dream::native::ninja;
    constexpr ProjectedBindings b{{{0, 0x8c001000, 0}, 0, 0}, 0x8c002000, 0, 0};
    constexpr unsigned lists = 0x8c003000, queue = 0xe0005000;
    DcMemory m;
    dream::sh4::Ctx c{};
    m.write32(b.draw.vertex.lists, lists);
    m.write32(lists + 8, queue);
    m.write32(b.screen + 0x70, kSource);
    c.r[5] = 3;
    c.r[6] = 1;
    TraceFile t;
    {
        DrawTrace trace(t.file);
        trace_3d_entry(c, m, b);
        c.r[8] = c.r[6];
        c.r[11] = c.r[5];
        c.r[5] = c.r[6] = 0;
        for (unsigned i = 0; i < 21; ++i) m.write32(kSource + 4 * i, 21 - i);
        trace_3d_result(c, m, b, Strip::TextureHEx);
        c.r[0] = 1;
        trace_3d_result(c, m, b, Strip::TextureEx);
        trace_3d_result(c, m, b, Strip::Polygon);
        c.r[0] = 0xffffffff;
        trace_3d_result(c, m, b, Strip::Polygon);
        m.write32(b.screen + 0x70, 0x0cfffff0);
        c.r[0] = 0;
        trace_3d_result(c, m, b, Strip::TextureEx);
    }
    t.rewind();
    t.expect(10, {queue, 4});
    t.expect(16, {queue, 3,  0,  15, 16, 17, 18, 19, 20, 21, 8, 9,
                  10,    11, 12, 13, 14, 1,  2,  3,  4,  5,  6, 7});
    t.expect(16, {queue, 3,  1,  16, 17, 18, 19, 20, 21, 0, 10, 11,
                  12,    13, 14, 15, 0,  4,  5,  6,  7,  8, 9,  0});
    t.expect(16, {queue, 3, 1, 18, 19, 20, 0,  0,  21, 0, 14, 15,
                  16,    0, 0, 17, 0,  10, 11, 12, 0,  0, 13, 0});
    t.expect(16, {queue, 3, 2});
    t.finish();
}

TEST_CASE("Only pending bursts are revoked when projection rejects a complete draw") {
    using namespace dream::native::ninja;
    unsigned reports = 0;
    DrawTrace trace(
        [](void* p, DrawTrace::Event tag, std::span<const Word>,
           std::span<const std::byte>) noexcept {
            if (tag == DrawTrace::Projected)
                ++*static_cast<unsigned*>(p);
        },
        &reports);
    SUBCASE("Kamui") {
        trace.policy(DrawTrace::Policy::Kamui);
    }
    SUBCASE("Ninja") {
        trace.policy(DrawTrace::Policy::Ninja);
    }
    DcMemory mem;
    dream::sh4::Ctx c{};
    std::array<Word, 8> data{};
    constexpr Word queue = 0xe0001000;
    trace.event(DrawTrace::Destination, {queue, 1});
    trace.store(0, queue, data.data());
    trace.event(DrawTrace::Destination, {queue + 32, 4});
    c.r[0] = 0xffffffff;
    trace_3d_result(c, mem, {}, Strip::Polygon);
    trace.store(32, queue + 32, data.data());
    CHECK(trace.owned(0));
    CHECK_FALSE(trace.owned(1));
    trace.event(DrawTrace::Destination, {queue + 64, 4});
    c.r[0] = 0;
    trace_3d_result(c, mem, {}, Strip::Polygon);
    trace.store(64, queue + 64, data.data());
    CHECK(trace.owned(2));
    CHECK(reports == 0);
}

TEST_CASE("DrawTrace in-memory observers share the file event boundaries without file IO") {
    struct Calls {
        unsigned events = 0;
        Word offset = 0;
        Word marker = 0;
        bool finished = false;
    } calls;
    auto receive = [](void* user, DrawTrace::Event tag, std::span<const Word> fields,
                      std::span<const std::byte> data) noexcept {
        auto& c = *static_cast<Calls*>(user);
        ++c.events;
        if (tag == DrawTrace::Store && fields.size() == 2 && data.size() == 32) {
            c.offset = fields[0];
            std::memcpy(&c.marker, data.data(), sizeof(Word));
        }
        c.finished = tag == DrawTrace::Finish;
    };
    {
        DrawTrace trace(receive, &calls);
        REQUIRE(DrawTrace::current() == &trace);
        CHECK(trace.context(receive) == &calls);
        CHECK(trace.context(nullptr) == nullptr);
        const Word packet[8] = {0x828c000a};
        trace.event(DrawTrace::Destination, {0xe0002000, 1});
        trace.store(64, 0xe0002000, packet);
        trace.store(96, 0xe0002020, packet);
        CHECK(calls.events == 2);
        CHECK(calls.offset == 64);
        CHECK(calls.marker == packet[0]);
    }
    CHECK(calls.finished);
    CHECK(calls.events == 3);
    CHECK_FALSE(DrawTrace::current());
}

TEST_CASE("DrawTrace batches committed native PREFs and drains a prefix before an alias") {
    struct Log {
        Word stores = 0, strips = 0, invalidations = 0;
        std::array<Word, 3> markers{};
        Word offset = 0, queue = 0;
    } log;
    const auto receive = [](void* user, DrawTrace::Event tag, std::span<const Word> meta,
                            std::span<const std::byte> data) noexcept {
        auto& out = *static_cast<Log*>(user);
        if (tag == DrawTrace::Invalidate)
            ++out.invalidations;
        if (tag != DrawTrace::NativeStrip && tag != DrawTrace::Store)
            return;
        if (tag == DrawTrace::NativeStrip) {
            ++out.strips;
            out.offset = meta[0];
            out.queue = meta[1];
        }
        for (std::size_t i = 0; i + 32 <= data.size() && out.stores < out.markers.size(); i += 32)
            std::memcpy(&out.markers[out.stores++], data.data() + i, sizeof(Word));
    };
    constexpr Word queue = 0xe0002000;
    bool batch = true, alias = false, interrupt = false;
    Word expected = 1;
    SUBCASE("complete run") {}
    SUBCASE("third PREF remaps to first physical slot") {
        alias = true;
        expected = 0;
    }
    SUBCASE("intervening event") {
        interrupt = true;
        expected = 0;
    }
    SUBCASE("ordinary listener") {
        batch = false;
        expected = 0;
    }
    std::array<std::uint8_t, 128> memory{};
    DrawTrace trace(receive, &log, batch);
    trace.event(DrawTrace::Destination, {queue, 3});
    DrawTrace::Strip strip(memory.data(), queue, 3);
    for (Word i = 0; i < 3; ++i) {
        const Word offset = alias && i == 2 ? 32 : 32 + i * 32;
        const Word words[8] = {1 + i};
        trace.store(offset, queue + i * 32, words);
        std::memcpy(memory.data() + offset, words, sizeof(words));
        if (interrupt && i == 1) {
            trace.event(DrawTrace::Step, {2, 0});
            CHECK(log.stores == 2);
        }
    }
    strip.finish();
    CHECK(log.strips == expected);
    CHECK(log.stores == 3);
    const std::array<Word, 3> markers{1, 2, 3};
    CHECK(log.markers == markers);
    if (expected) {
        CHECK(log.offset == 32);
        CHECK(log.queue == queue);
    }
    const Word other[8]{};
    trace.store(32, queue, other);
    CHECK(log.invalidations == 1);
}

TEST_CASE("DrawTrace scopes isolate threads and restore the previous file after nesting") {
    TraceFile first, second;
    CHECK(DrawTrace::current() == nullptr);
    {
        DrawTrace outer(first.file);
        REQUIRE(outer.good());
        CHECK(DrawTrace::current() == &outer);
        CHECK(DrawTrace::for_burst() == &outer);
        bool isolated = false;
        std::thread([&] { isolated = !DrawTrace::current() && !DrawTrace::for_burst(); }).join();
        CHECK(isolated);
        outer.event(DrawTrace::Reset);
        {
            DrawTrace inner(second.file);
            CHECK(DrawTrace::current() == &inner);
            CHECK(DrawTrace::for_burst() == &inner);
            constexpr std::array<Word, 2> payload{0x80000000u, 0x7fc01234u};
            inner.event(DrawTrace::Store, {0x4000, 0xe0004000}, payload);
            // A partial word must leave the next event aligned.
            inner.bytes(DrawTrace::Render, {}, std::as_bytes(std::span{payload}).first(3));
            inner.event(DrawTrace::VBlank, {7});
        }
        CHECK(DrawTrace::current() == &outer);
        CHECK(DrawTrace::for_burst() == &outer);
        outer.event(DrawTrace::VBlank, {9});
    }
    CHECK(DrawTrace::current() == nullptr);
    first.rewind();
    first.expect(7, {});
    first.expect(9, {9});
    first.finish();
    second.rewind();
    second.expect(3, {0x4000, 0xe0004000, 0x80000000u, 0x7fc01234u});
    second.expect(12, {6});
    second.expect(9, {7});
    second.finish();
}

TEST_CASE("DrawTrace records raw vertices before a nested request and closes outcomes inside out") {
    DcMemory mem;
    TraceFile log;
    GraphicsRecorder recorder(kSites, {.requests = 2, .vertices = 2});
    Observe scope({.recorder = &recorder});
    constexpr Draw draw{DrawFormat::TextureHEx, 41, kSource, 2, 3};
    for (Word i = 0; i < 14; ++i) mem.write32(kSource + i * 4, i + 1);
    mem.write32(kSource, 0x7fc01234);
    {
        DrawTrace trace(log.file);
        const bool hit = try_graphics(25, mem, draw, [&](Fallback* why) noexcept {
            mem.write32(kSource, 0);
            const bool nested =
                try_graphics(25, mem, Texture{42, 19}, [](Fallback*) noexcept { return true; });
            if (nested && why)
                *why = Fallback::Budget;
            return false;
        });
        CHECK_FALSE(hit);
    }
    log.rewind();
    log.expect(
        1, {25, 5, 41, 1, 2, kSource, 3, 0x7fc01234, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14});
    log.expect(1, {25, 0, 42, 19});
    log.expect(2, {1});  // nested hit
    log.expect(2, {5});  // outer budget fallback
    log.finish();
}

TEST_CASE("DrawTrace keeps draw metadata without stale vertices when a snapshot is unavailable") {
    DcMemory mem;
    TraceFile log;
    GraphicsRecorder recorder(kSites, {.requests = 4, .vertices = 2, .per_draw = 2});
    Observe scope({.recorder = &recorder});
    constexpr Draw draw{DrawFormat::Polygon, 7, kSource, 1, 0};
    mem.write32(kSource + 12, 0xff008800);
    {
        DrawTrace trace(log.file);
        record_graphics(25, mem, draw);
        record_graphics(25, mem, Draw{draw.format, 8, kSource + 1, 1, 0});
        record_graphics(25, mem, Draw{draw.format, 9, kSource, 3, 0});
        record_graphics(25, mem, Draw{draw.format, 10, kSource, 2, 0});
        record_graphics(25, mem, draw);
        record_graphics(99, mem, draw);
        record_graphics(98, mem, Texture{0x8c012345, 17});
    }
    CHECK(recorder.totals().invalid_draws == 1);
    CHECK(recorder.totals().limited_draws == 2);
    CHECK(recorder.totals().dropped == 1);
    CHECK(recorder.totals().unregistered == 2);
    log.rewind();
    log.expect(1, {25, 5, 7, 2, 1, kSource, 0, 0, 0, 0, 0, 0, 0xff008800, 0});
    log.expect(2, {0});
    log.expect(1, {25, 5, 8, 2, 1, kSource + 1, 0});
    log.expect(2, {0});
    log.expect(1, {25, 5, 9, 2, 3, kSource, 0});
    log.expect(2, {0});
    log.expect(1, {25, 5, 10, 2, 2, kSource, 0});
    log.expect(2, {0});
    log.expect(12, {25});  // Registered, but the request buffer was full.
    log.expect(12, {99, 5, 7});
    log.expect(12, {98, 0, 0x8c012345});
    log.finish();
}

TEST_CASE("Replay does not snapshot live vertices or suppress the graphics handler") {
    DcMemory mem;
    GraphicsRecorder recorder(kSites, {.requests = 3});
    Observe scope({.recorder = &recorder});
    constexpr Draw draw{DrawFormat::TextureEx, 6, kSource, 4, 1};
    unsigned pauses = 0;
    DrawTrace trace(
        [](void* user, DrawTrace::Event tag, std::span<const Word>,
           std::span<const std::byte>) noexcept {
            if (tag == DrawTrace::Replay)
                ++*static_cast<unsigned*>(user);
        },
        &pauses);
    trace.policy(DrawTrace::Policy::Live);
    unsigned calls = 0;
    const auto handle = [&](auto) noexcept {
        ++calls;
        return true;
    };
    for (int i = 0; i < 6; ++i) {
        DrawTrace::ReplayScope correction(true);
        CHECK_FALSE(DrawTrace::for_burst());
        REQUIRE(try_graphics(25, mem, draw, handle));
    }
    CHECK(DrawTrace::for_burst() == &trace);
    CHECK(calls == 6);
    CHECK(pauses == 1);
    CHECK(recorder.records().empty());
    REQUIRE(try_graphics(25, mem, draw, handle));
    CHECK(recorder.records().size() == 1);
    CHECK(calls == 7);
}

TEST_CASE("Disabling DrawTrace preserves SDK recording and never writes to the enclosing trace") {
    DcMemory mem;
    TraceFile log;
    GraphicsRecorder recorder(kSites, {.requests = 3});
    Observe scope({.recorder = &recorder});
    constexpr Draw draw{DrawFormat::TextureEx, 6, kSource, 4, 1};
    record_graphics(25, mem, Begin{5, 1, draw.format});
    {
        DrawTrace outer(log.file);
        record_graphics(25, mem, draw);
        {
            DrawTrace muted(nullptr);
            CHECK_FALSE(muted.good());
            CHECK(DrawTrace::current() == nullptr);
            CHECK_FALSE(DrawTrace::for_burst());
            record_graphics(25, mem, End{7});
        }
        CHECK(DrawTrace::current() == &outer);
        CHECK(DrawTrace::for_burst() == &outer);
    }
    REQUIRE(recorder.records().size() == 3);
    CHECK(recorder.records()[1].capture == VertexCapture::None);
    CHECK(recorder.vertices().empty());
    log.rewind();
    log.expect(1, {25, 5, 6, 0, 4, kSource, 1});
    log.expect(2, {0});
    log.finish();
}

TEST_CASE("DrawTrace stores consecutive SDK bursts and invalidates an overwritten RAM slot once") {
    TraceFile log;
    constexpr Word queue = 0xe0004000;
    constexpr Word first = 0x4000, second = 0x9020;
    constexpr std::array<Word, 8> header{0x8200000a, 1, 2, 3, 4, 5, 6, 7};
    constexpr std::array<Word, 8> vertex{0xf0000000, 8, 9, 10, 11, 12, 13, 14};
    {
        DrawTrace trace(log.file);
        trace.store(first, queue, header.data());  // No cursor yet.
        trace.event(DrawTrace::Destination, {queue, 2});
        trace.store(first, queue, header.data());
        trace.store(0xa000, queue + 64, vertex.data());  // Unrelated PREF between the two.
        trace.store(second, queue + 32, vertex.data());
        trace.store(0xa000, queue + 64, vertex.data());  // Cursor exhausted.
        trace.store(first, queue + 0x01000000, vertex.data());
        trace.store(first, queue + 0x01000000, vertex.data());
        trace.store(second, queue + 32, vertex.data());
    }
    log.rewind();
    log.expect(DrawTrace::Destination, {queue, 2});
    log.expect(DrawTrace::Store, {first, queue, 0x8200000a, 1, 2, 3, 4, 5, 6, 7});
    log.expect(DrawTrace::Store, {second, queue + 32, 0xf0000000, 8, 9, 10, 11, 12, 13, 14});
    log.expect(DrawTrace::Invalidate, {first});
    log.expect(DrawTrace::Invalidate, {second});
    log.finish();
}

TEST_CASE("DrawTrace tracks actual clipped output after the header and stops at its last vertex") {
    TraceFile log;
    constexpr Word queue = 0xe0004000;
    constexpr std::array<Word, 8> header{0x8200000a, 1, 2, 3};
    constexpr std::array<Word, 8> vertex{0xe0000000, 1, 2, 3, 4, 5, 6};
    constexpr std::array<Word, 8> end{0xf0000000, 8, 9, 10, 11, 12, 13};
    constexpr std::array output{vertex, vertex, vertex, end};
    {
        DrawTrace trace(log.file);
        trace.event(DrawTrace::Destination, {queue, 4});
        trace.store(0, queue, header.data());
        trace.clipped(queue, output);
        Word offset = 32;
        for (const auto& packet : output) {
            trace.store(offset, queue + offset, packet.data());
            offset += 32;
        }
        trace.store(offset, queue + offset, end.data());

        trace.event(DrawTrace::Destination, {queue, 4});
        trace.event(DrawTrace::Direct, {0, queue}, header);
        trace.clipped(queue, {});
        trace.store(192, queue + 32, end.data());
        trace.clipped(queue, output);  // No pending destination.
    }
    log.rewind();
    log.expect(10, {queue, 4});
    log.expect(3, {0, queue, 0x8200000a, 1, 2, 3, 0, 0, 0, 0});
    REQUIRE(log.word() == ((34u << 8) | 17u));
    CHECK(log.word() == queue);
    CHECK(log.word() == 4);
    for (const auto& packet : output)
        for (const auto expected : packet) CHECK(log.word() == expected);
    for (Word offset = 32; offset < 128; offset += 32)
        log.expect(3, {offset, queue + offset, 0xe0000000, 1, 2, 3, 4, 5, 6, 0});
    log.expect(3, {128, queue + 128, 0xf0000000, 8, 9, 10, 11, 12, 13, 0});
    log.expect(10, {queue, 4});
    log.expect(14, {0, queue, 0x8200000a, 1, 2, 3, 0, 0, 0, 0});
    log.expect(17, {queue, 0});
    log.expect(12, {17});
    log.finish();
}

TEST_CASE("DrawTrace follows the selected TA bank across same-frame renders and both restores") {
    using dream::pvr::Core;
    dream::System sys;
    Core core(sys.sched, sys.holly, sys.spg, sys.memory);
    constexpr Word a = 0x100000, b = 0x200000, target = 0x01000680;
    constexpr Word opaque = 0, translucent = 0x02000000;
    const std::vector<Word> list_a{opaque, 1, 2, 3, 4, 5, 6, 7};
    const std::vector<Word> list_b{translucent, 8, 9, 10, 11, 12, 13, 14};
    std::vector<std::vector<Word>> draws;
    core.on_render = [&](const auto& words) { draws.push_back(words); };
    const auto stage = [&](Word base, const std::vector<Word>& packet) {
        core.write(Core::kRegBase + Core::kTaIspBase, base, 4);
        core.write(Core::kRegBase + Core::kTaListInit, 0x80000000, 4);
        core.write_burst(Core::kFifoBase, packet.data());
    };
    const auto submit = [&](Word param) {
        core.write(Core::kRegBase + Core::kParamBase, param, 4);
        core.write(Core::kRegBase + Core::kStartRender, 1, 4);
    };

    TraceFile log;
    {
        DrawTrace trace(log.file);
        core.write(Core::kRegBase + Core::kFbWSof1, target, 4);
        stage(a, list_a);
        stage(b, list_b);
        dream::Checkpoint saved;
        core.capture(saved);
        {
            DrawTrace muted(nullptr);
            dream::Checkpoint plain;
            core.capture(plain);
            CHECK(*plain.image() == *saved.image());
        }
        submit(b);  // Consume the active list before the older saved one.
        submit(a);
        saved.restore();  // Cached in-process checkpoint.
        CHECK(core.ta.stream == list_b);
        submit(a);
        CHECK(core.ta.stream == list_b);
        submit(a);  // A was consumed. PARAM_BASE still names A but the actual stream is B.
        dream::Checkpoint loaded(saved.image());
        core.capture(loaded);
        CHECK(core.ta.stream.empty());
        loaded.restore();  // Restore actions rebound from the serialized image.
        submit(a);
        submit(b);
        CHECK(sys.spg.frames() == 0);
    }
    const std::vector<std::vector<Word>> expected{list_b, list_a, list_a, list_b, list_a, list_b};
    CHECK(draws == expected);
    log.rewind();
    log.expect(DrawTrace::List, {a, DrawTrace::Init, 0});
    log.expect(DrawTrace::List, {b, DrawTrace::Init, 8});
    const auto saved_a = [&] {
        log.expect(DrawTrace::Render,
                   {0, a, target, a, DrawTrace::Saved, opaque, 1, 2, 3, 4, 5, 6, 7});
    };
    const auto current_b = [&](Word param, DrawTrace::Source source) {
        log.expect(DrawTrace::Render,
                   {0, b, target, param, source, translucent, 8, 9, 10, 11, 12, 13, 14});
    };
    current_b(b, DrawTrace::Active);
    saved_a();
    log.expect(DrawTrace::Restore, {b, 8, 0});
    saved_a();
    current_b(a, DrawTrace::Fallback);
    log.expect(DrawTrace::Restore, {b, 8, 0});
    saved_a();
    current_b(b, DrawTrace::Active);
    log.finish();
}
}  // namespace
