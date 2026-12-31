#include <array>
#include <iterator>
#include <stdexcept>
#include <utility>

#include "dream/runtime/mem/dc_memory.h"

#include "doctest.h"
#include "native/graphics.h"

namespace {
using dream::mem::DcMemory;
using dream::native::ninja::Fallback;
using namespace dream::native::sdk;

constexpr std::array<std::uint32_t, 1> kSites{42};
constexpr Draw kDraw{DrawFormat::TextureHEx, 7, 0x8d004000, 2, 1};

TEST_CASE("Graphics records preserve submission order and notify each observer once") {
    DcMemory mem;
    constexpr std::array sites{10u, 42u};
    GraphicsRecorder recorder(sites);
    struct Events {
        unsigned textures = 0, draws = 0, requests = 0;
    } events;
    Observer sink{&events};
    sink.texture = [](void* p, std::uint32_t, std::uint32_t) noexcept {
        ++static_cast<Events*>(p)->textures;
    };
    sink.draw = [](void* p, const Draw&) noexcept { ++static_cast<Events*>(p)->draws; };
    sink.graphics = [](void* p, const GraphicsRequest&) noexcept {
        ++static_cast<Events*>(p)->requests;
    };
    sink.recorder = &recorder;
    const GraphicsRequest sequence[]{
        Upload{7, 8, 9, 64},       Texture{7, 23}, Palette{7, 4}, RenderState{7, 3, 1},
        Begin{7, 1, kDraw.format}, kDraw,          End{7}};
    {
        Observe outer(sink);
        for (const auto& request : sequence) {
            if (std::holds_alternative<Draw>(request)) {
                CHECK(try_graphics(42, mem, request, [](Fallback*) noexcept { return true; }));
            } else {
                record_graphics(10, mem, request);
            }
        }
    }
    CHECK(events.textures == 1);
    CHECK(events.draws == 1);
    CHECK(events.requests == std::size(sequence));
    const auto records = recorder.records();
    REQUIRE(records.size() == std::size(sequence));
    for (std::size_t i = 0; i < records.size(); ++i) {
        const bool draw = std::holds_alternative<Draw>(sequence[i]);
        CHECK(records[i].request.index() == sequence[i].index());
        CHECK(records[i].site == (draw ? 42u : 10u));
        CHECK(records[i].outcome == (draw ? GraphicsOutcome::Hit : GraphicsOutcome::Observed));
        CHECK(recorder.totals().by_kind[i] == 1);
    }
    CHECK(std::get<Texture>(records[1].request).number == 23);
    CHECK(records[5].capture == VertexCapture::None);
    CHECK_FALSE(recorder.incomplete());
    REQUIRE(recorder.stats().size() == 2);
    CHECK(recorder.stats()[0].requests() == 6);
    CHECK(recorder.stats()[0].attempts() == 0);
    CHECK(recorder.stats()[1].hits() == 1);
    CHECK(recorder.stats()[1].count(GraphicsOutcome::Count) == 0);
}

TEST_CASE("Muted and unregistered hooks still invoke the handler once without counters") {
    DcMemory mem;
    constexpr std::array duplicate{42u, 1u, 42u};
    CHECK_THROWS_AS(GraphicsRecorder{duplicate}, std::invalid_argument);
    GraphicsRecorder recorder(kSites);
    unsigned calls = 0;
    auto handler = [&](Fallback* why) noexcept {
        ++calls;
        return why == nullptr;
    };
    {
        Observe outer({.recorder = &recorder});
        CHECK(observing_graphics());
        {
            Observe mute({});
            CHECK_FALSE(observing_graphics());
            record_graphics(42, mem, kDraw);
            CHECK(try_graphics(42, mem, kDraw, handler));
        }
        CHECK(try_graphics(99, mem, kDraw, handler));
        record_graphics(42, mem, End{7});
    }
    CHECK(try_graphics(42, mem, kDraw, handler));
    CHECK(calls == 3);
    CHECK(recorder.totals().unregistered == 1);
    REQUIRE(recorder.records().size() == 1);
    CHECK(std::holds_alternative<End>(recorder.records()[0].request));
    CHECK(recorder.stats()[0].requests() == 1);
}

TEST_CASE("Nested requests preserve the pending native result until the handler returns") {
    DcMemory mem;
    GraphicsRecorder recorder(kSites, {.requests = 2});
    Observe scope({.recorder = &recorder});
    CHECK_FALSE(try_graphics(42, mem, kDraw, [&](Fallback* why) noexcept {
        record_graphics(42, mem, End{7});
        recorder.clear_records();
        recorder.reset();
        if (why)
            *why = Fallback::Source;
        return false;
    }));
    REQUIRE(recorder.records().size() == 2);
    CHECK(recorder.records()[0].outcome == GraphicsOutcome::Source);
    CHECK(recorder.records()[1].outcome == GraphicsOutcome::Observed);
    CHECK(recorder.stats()[0].requests() == 2);
    CHECK(recorder.stats()[0].attempts() == 1);
}

TEST_CASE("Counters distinguish every native fallback without filling either buffer") {
    DcMemory mem;
    GraphicsRecorder recorder(kSites, {.requests = 0, .vertices = 1});
    Observe scope({.recorder = &recorder});
    constexpr std::pair<Fallback, GraphicsOutcome> reasons[]{
        {Fallback::None, GraphicsOutcome::Declined},
        {Fallback::Disabled, GraphicsOutcome::Disabled},
        {Fallback::Arguments, GraphicsOutcome::Arguments},
        {Fallback::Budget, GraphicsOutcome::Budget},
        {Fallback::Source, GraphicsOutcome::Source},
        {Fallback::Destination, GraphicsOutcome::Destination},
        {Fallback::Tracing, GraphicsOutcome::Tracing}};
    for (const auto& [reason, outcome] : reasons) {
        CHECK_FALSE(try_graphics(42, mem, kDraw, [&](Fallback* why) noexcept {
            if (why)
                *why = reason;
            return false;
        }));
        CHECK(recorder.stats()[0].count(outcome) == 1);
    }
    CHECK(recorder.stats()[0].attempts() == std::size(reasons));
    CHECK(recorder.totals().by_kind[GraphicsRequest{kDraw}.index()] == std::size(reasons));
    CHECK(recorder.records().empty());
    CHECK(recorder.vertices().empty());
    CHECK(recorder.totals().limited_draws == 0);
    CHECK(recorder.totals().dropped == 0);
    CHECK_FALSE(recorder.incomplete());
}

TEST_CASE("Graphics snapshots precede native stores and remain independent after overflow") {
    DcMemory mem;
    constexpr auto source = 0x0c004000u;
    for (unsigned i = 0; i < 14; ++i) mem.write32(source + i * 4, 0x7fc00000u + i);
    GraphicsRecorder recorder(kSites, {.requests = 1, .vertices = 4});
    Observe scope({.recorder = &recorder});
    CHECK(try_graphics(42, mem, kDraw, [&](Fallback*) noexcept {
        mem.write32(source, 0);
        return true;
    }));
    CHECK_FALSE(try_graphics(42, mem, kDraw, [](Fallback* why) noexcept {
        if (why)
            *why = Fallback::Budget;
        return false;
    }));
    REQUIRE(recorder.records().size() == 1);
    CHECK(recorder.records()[0].capture == VertexCapture::Complete);
    CHECK(recorder.records()[0].outcome == GraphicsOutcome::Hit);
    CHECK(recorder.records()[0].vertex_count == 2);
    REQUIRE(recorder.vertices().size() == 2);
    CHECK(recorder.vertices()[0].x == 0x7fc00000u);
    CHECK(recorder.vertices()[1].offset_color == 0x7fc0000du);
    CHECK(recorder.incomplete());
    CHECK(recorder.totals().dropped == 1);
    CHECK(recorder.totals().by_kind[GraphicsRequest{kDraw}.index()] == 2);
    recorder.clear_records();
    CHECK_FALSE(recorder.incomplete());
    CHECK(recorder.records().empty());
    CHECK(recorder.vertices().empty());
    CHECK(recorder.totals().dropped == 1);
    CHECK(recorder.stats()[0].attempts() == 2);
    CHECK(recorder.stats()[0].count(GraphicsOutcome::Budget) == 1);
    record_graphics(42, mem, kDraw);
    REQUIRE(recorder.vertices().size() == 2);
    CHECK(recorder.vertices()[0].x == 0);
    recorder.reset();
    CHECK(recorder.records().empty());
    CHECK(recorder.vertices().empty());
    CHECK(recorder.totals().dropped == 0);
    CHECK(recorder.totals().by_kind[GraphicsRequest{kDraw}.index()] == 0);
    REQUIRE(recorder.stats().size() == 1);
    CHECK(recorder.stats()[0].site == 42);
    CHECK(recorder.stats()[0].requests() == 0);
}

TEST_CASE("A strip must fit both vertex limits in full, leaving room for later strips") {
    DcMemory mem;
    GraphicsRecorder recorder(kSites, {.requests = 4, .vertices = 3, .per_draw = 2});
    Observe scope({.recorder = &recorder});
    auto draw = kDraw;
    for (auto count : {3u, 2u, 2u, 1u}) {
        draw.count = count;
        record_graphics(42, mem, draw);
    }
    const auto records = recorder.records();
    REQUIRE(records.size() == 4);
    CHECK(records[0].capture == VertexCapture::Limit);
    CHECK(records[0].vertex_count == 0);
    CHECK(records[1].vertex_count == 2);
    CHECK(records[2].capture == VertexCapture::Limit);
    CHECK(records[2].vertex_count == 0);
    CHECK(records[3].first_vertex == 2);
    CHECK(records[3].vertex_count == 1);
    CHECK(recorder.vertices().size() == 3);
    CHECK(recorder.totals().limited_draws == 2);
    CHECK(recorder.incomplete());
    recorder.clear_records();
    CHECK_FALSE(recorder.incomplete());
    CHECK(recorder.totals().limited_draws == 2);
}

TEST_CASE("Invalid strips never read across a RAM mirror or issue device accesses") {
    dream::mem::NullRegion device;
    DcMemory mem;
    mem.map_mmio(0x005f9000, 0x005f9fff, &device);
    unsigned accesses = 0;
    mem.on_device_access = [&] { ++accesses; };
    GraphicsRecorder recorder(kSites, {.requests = 3, .vertices = 8});
    Observe scope({.recorder = &recorder});
    auto draw = kDraw;
    for (auto address : {0x0cffffe4u, 0xa05f9000u, 0x8c004001u}) {
        draw.vertices = address;
        record_graphics(42, mem, draw);
    }
    CHECK(accesses == 0);
    CHECK(mem.faults().total() == 0);
    CHECK(recorder.vertices().empty());
    REQUIRE(recorder.records().size() == 3);
    for (const auto& record : recorder.records()) {
        CHECK(record.capture == VertexCapture::Invalid);
        CHECK(record.vertex_count == 0);
    }
    CHECK(recorder.totals().invalid_draws == 3);
    CHECK(recorder.incomplete());
}
}  // namespace
