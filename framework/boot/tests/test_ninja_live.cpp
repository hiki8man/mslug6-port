#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <ostream>
#include <span>
#include <thread>
#include <vector>

#include "dream/runtime/holly/sysblock.h"
#include "dream/runtime/pvr/core.h"
#include "dream/runtime/pvr/draw_trace.h"
#include "dream/runtime/pvr/host_draw.h"
#include "dream/runtime/sh4/dmac.h"
#include "dream/runtime/system.h"

#include "doctest.h"
#include "video/ninja_commands.h"
#include "video/ninja_live.h"

namespace {
using namespace dream;
using Trace = pvr::DrawTrace;
using Word = std::uint32_t;
using Mode = boot::NinjaMode;

struct Submit {
    std::vector<Word> words;
    std::vector<Word> groups;
    void submit(Word frame = 100) {
        auto& t = *Trace::current();
        words.clear();
        groups.clear();
        constexpr Word queue = 0xe0002000;
        constexpr std::array vertices{native::sdk::Vertex{1, 2, 3, 4, 5, 6, 0},
                                      native::sdk::Vertex{3, 4, 5, 6, 7, 8, 0},
                                      native::sdk::Vertex{2, 4, 6, 8, 0, 12, 0}};
        for (Word color : {0x828c000au, 0x808c000au}) {
            t.bytes(Trace::Request, {7, 5, 8, 0, 3, 0x8c000000, 0},
                    std::as_bytes(std::span{vertices}));
            t.event(Trace::Destination, {queue, 4});
            const auto first = static_cast<Word>(words.size());
            words.insert(words.end(), {color, 1, 2, 3, 0, 0, 0, 0});
            for (Word i = 0; i < vertices.size(); ++i) {
                const auto& v = vertices[i];
                words.insert(words.end(), {i == 2 ? 0xf0000000u : 0xe0000000u, v.x, v.y, v.z, v.u,
                                           v.v, v.color, 0xdeadbeef});
            }
            for (Word i = 0; i < 4; ++i)
                t.event(Trace::Direct, {first + i * 8, queue + i * 32},
                        std::span{words}.subspan(first + i * 8, 8));
            t.event(Trace::Outcome, {0});
            words.resize(words.size() + 8);
            groups.insert(groups.end(), {10 + first, 1, 2, 3, 4});
        }
        t.event(Trace::Render, {frame, 0, 0, 0, Trace::Active}, words);
    }
};

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
TEST_CASE("Native queue retains FIFO order, raw gaps and reversible packets after teardown") {
    using Core = pvr::Core;
    const Word one = std::bit_cast<Word>(1.f), two = std::bit_cast<Word>(2.f);
    const std::array<Word, 12> positions{one, 0, one, 12, two, one, two, 13, 0, two, one, 14};
    const std::array<Word, 32> raw{0x8200000a, 5,   6,   7,   8,   9,   10,   11,
                                   0xe0000000, 0,   one, one, 0,   0,   0xa1, 0xdeadcafe,
                                   0xe0000000, one, 0,   two, one, 0,   0xa2, 0xdeadcafe,
                                   0xf0000000, two, two, two, one, two, 0xa3, 0xdeadcafe};
    std::shared_ptr<const boot::NinjaBatch> batch;
    std::vector<Word> full, compact;
    bool mixed = false;
    SUBCASE("only owned packets, zero queued words") {}
    SUBCASE("owned, raw, owned") {
        mixed = true;
    }
    {
        System sys;
        Core core(sys.sched, sys.holly, sys.spg, sys.memory);
        pvr::HostDraw host(sys.memory, true);
        pvr::HostStrip::Queues sq{};
        sq[0][4] = two;
        sq[0][7] = 0x1234;
        constexpr Word start = 0x102000;
        for (Word tag : {1u, 2u}) {
            if (tag == 2 && mixed)
                for (unsigned i = 0; i < raw.size(); i += 8)
                    core.write_burst(Core::kFifoBase, raw.data() + i);
            REQUIRE(host.submit(sys.memory, start, 0, {0x82000002, tag, 0, 0}, sq,
                                reinterpret_cast<const std::uint8_t*>(positions.data()), 16, 3));
            REQUIRE(host.transfer(sys.memory, core, start, 4) == 4);
        }
        core.on_render = [&](const auto& stream) {
            batch = boot::NinjaCapture::take(stream);
            REQUIRE(batch);
            batch->copy_stream(stream, compact, true);
            batch->copy_stream(stream, full, false);
            host.require_words();
            CHECK(batch->expanded(full) == stream);
            CHECK(batch->expanded(compact) == stream);
        };
        core.write(Core::kRegBase + Core::kStartRender, 1, 4);
    }
    REQUIRE(batch);
    CHECK(batch->owned_words == 64);
    CHECK(compact.size() == (mixed ? raw.size() : 0));
    std::array<Word, 12> groups{};
    groups[4] = 27;
    groups[8] = 31;
    for (const auto* source : {&full, &compact}) {
        render::DisplayList ta;
        boot::NinjaFrames video;
        video.mode = Mode::Ninja;
        video.direct = true;
        auto& frame = video.decode(ta, *source, groups, batch.get());
        REQUIRE(frame.has_native());
        REQUIRE(frame.vertices.empty());
        REQUIRE(frame.vertex_count() == (mixed ? 9 : 6));
        REQUIRE(frame.lists[2].size() == (mixed ? 3 : 2));
        CHECK(frame.lists[2].front().native_depth == 2.f);
        CHECK(frame.lists[2].back().isp == 2);
        CHECK(frame.lists[2].back().sprite_group == (mixed ? 31 : 27));
        CHECK_FALSE(render::polygon_tiles(frame, frame.lists[2].front()));
        if (mixed)
            CHECK(render::polygon_tiles(frame, frame.lists[2][1]));
        frame.vertices.push_back({0, 0, 0, 2, 0, 0xb1, 0});
        render::Polygon tail{};
        tail.first = static_cast<Word>(frame.borrowed);
        tail.count = 1;
        CHECK(render::polygon_tiles(frame, tail));
        std::vector<render::Vertex> upload(frame.vertex_count());
        frame.write_vertices(upload);
        frame.materialize_vertices();
        CHECK_FALSE(frame.has_native());
        CHECK(upload.back().base == 0xb1);
        CHECK(upload.front().u == 0);
        CHECK(upload.front().offset == 0);
        if (mixed)
            CHECK(upload[5].offset == 0);
        const auto bytes = batch->expanded(*source);
        ta.feed_stream(bytes.data(), bytes.size(), groups);
        REQUIRE(ta.frame().vertex_count() == tail.first);
        REQUIRE(frame.vertices.size() == upload.size());
        for (std::size_t i = 0; i < upload.size(); ++i) {
            using Bits = std::array<Word, 7>;
            CHECK(std::bit_cast<Bits>(frame.vertices[i]) == std::bit_cast<Bits>(upload[i]));
            if (i < tail.first)
                CHECK(std::bit_cast<Bits>(ta.frame().vertices[i]) ==
                      std::bit_cast<Bits>(upload[i]));
        }
        auto invalid = *batch;
        ++invalid.strips.back().count;
        auto& restored = video.decode(ta, *source, groups, &invalid);
        CHECK(&restored == &ta.frame());
        CHECK(restored.vertex_count() == tail.first);
        CHECK_FALSE(video.using_commands());
    }
}
#endif

TEST_CASE("Live Ninja scope only consumes this thread's exact pending PVR submission") {
    REQUIRE_FALSE(Trace::current());
    boot::NinjaCapture disabled(Mode::Off);
    CHECK_FALSE(Trace::current());
    std::shared_ptr<const boot::NinjaBatch> kept;
    {
        boot::NinjaCapture capture(Mode::Draw);
        REQUIRE(Trace::current());
        const auto* observer = Trace::current();
        boot::NinjaCapture nested(Mode::Draw);
        REQUIRE(observer == Trace::current());
        Submit test;
        test.submit();
        bool leaked = true;
        std::thread other(
            [&] { leaked = Trace::current() || boot::NinjaCapture::take(test.words); });
        other.join();
        CHECK_FALSE(leaked);
        auto wrong = test.words;
        CHECK_FALSE(boot::NinjaCapture::take(wrong));
        CHECK_FALSE(boot::NinjaCapture::take(test.words));
        test.submit();
        kept = boot::NinjaCapture::take(test.words);
        REQUIRE(kept);
        CHECK(kept->serial == 2);
        CHECK(kept->covered);
        CHECK_FALSE(boot::NinjaCapture::take(test.words));
        test.submit();
        Trace::current()->event(Trace::Restore, {0, 0, 90});
        CHECK_FALSE(boot::NinjaCapture::take(test.words));
        test.submit();
        test.submit();
        const auto latest = boot::NinjaCapture::take(test.words);
        REQUIRE(latest);
        CHECK(latest->serial == 5);
    }
    CHECK_FALSE(Trace::current());
    CHECK(kept->strips.size() == 2);
    CHECK(kept->vertices.at(3).color == 6);
}

TEST_CASE("Live Ninja switches entire draws, keeps header tags and rejects wrong assembly") {
    boot::NinjaCapture capture(Mode::Verify);
    Submit test;
    test.submit();
    auto batch = boot::NinjaCapture::take(test.words);
    REQUIRE(batch);
    REQUIRE(batch->covered);
    boot::NinjaFrames video;
    render::DisplayList ta;
    const auto decode = [&](const boot::NinjaBatch* b) -> render::Frame& {
        return video.decode(ta, test.words, test.groups, b);
    };
    CHECK(&decode(batch.get()) == &ta.frame());
    video.mode = Mode::Verify;
    CHECK(&decode(batch.get()) == &ta.frame());
    CHECK(video.matched == 1);
    CHECK(video.selected == 0);
    video.mode = Mode::Draw;
    auto& chosen = decode(batch.get());
    REQUIRE(&chosen != &ta.frame());
    CHECK(chosen.lists[2].at(0).sprite_group == 10);
    CHECK(chosen.lists[0].at(0).sprite_group == 50);
    CHECK(video.using_commands());
    REQUIRE(&decode(nullptr) == &ta.frame());
    CHECK_FALSE(video.using_commands());
    boot::NinjaBatch bad(*batch);
    SUBCASE("damaged second strip") {
        ++bad.vertices.back().x;
    }
    SUBCASE("reused first header") {
        bad.strips[1].header = 0;
    }
    SUBCASE("truncated last strip") {
        bad.strips[1].count = 2;
    }
    SUBCASE("word alignment") {
        ++bad.strips[0].header;
    }
    SUBCASE("invalid vertex span") {
        bad.strips[1].first = 0xffffffff;
    }
    SUBCASE("trailing unsupported packet") {
        test.words.resize(test.words.size() + 8);
    }
    SUBCASE("unchanged material, incorrect sprite tag source") {
        test.words[40] = test.words[0];
        bad.strips[1].material = bad.strips[0].material;
        bad.strips[1].header = 0;
    }
    CHECK(&decode(&bad) == &ta.frame());
    CHECK(ta.frame().strips == 2);
    CHECK(video.mismatch == 1);
    CHECK(video.selected == 1);
}

TEST_CASE("Live Ninja faster decoding audits covered draws and locks out on discrepancy") {
    boot::NinjaCapture capture(Mode::Fast);
    Submit test;
    test.submit();
    auto batch = boot::NinjaCapture::take(test.words);
    REQUIRE(batch);
    boot::NinjaBatch b(*batch);
    boot::NinjaFrames video;
    video.mode = Mode::Fast;
    render::DisplayList ta;
    const auto choose = [&] {
        return &video.decode(ta, test.words, test.groups, &b) != &ta.frame();
    };
    b.covered = false;
    CHECK(choose());
    CHECK(choose());
    CHECK(video.fast == 0);
    b.covered = true;
    for (int i = 0; i < 64; ++i) REQUIRE(choose());
    CHECK(video.fast == 63);
    ++b.vertices.back().y;
    CHECK_FALSE(choose());
    CHECK(video.mismatch == 1);
    --b.vertices.back().y;
    CHECK(choose());
    CHECK(choose());
    CHECK(video.fast == 63);
    b.issue = boot::NinjaIssue::Restore;
    CHECK_FALSE(choose());
}

TEST_CASE("Replay suspends only live collection and drops stale candidates") {
    Submit test;
    SUBCASE("diagnostic listeners remain active") {
        boot::NinjaCapture capture(Mode::Verify);
        Trace::ReplayScope replay(true);
        REQUIRE(Trace::current());
        test.submit();
        CHECK(boot::NinjaCapture::take(test.words));
        return;
    }
    SUBCASE("correction followed by a normal step") {
        boot::NinjaCapture capture(Mode::Fast);
        auto* t = Trace::current();
        REQUIRE(t);
        test.submit();
        try {
            Trace::ReplayScope replay(true);
            CHECK(Trace::paused());
            CHECK_FALSE(Trace::current());
            CHECK_FALSE(boot::NinjaCapture::take(test.words));
            {
                Trace::ReplayScope inner(true);
                CHECK_FALSE(Trace::current());
            }
            CHECK(Trace::paused());
            throw 1;
        } catch (int) {
        }
        REQUIRE(Trace::current() == t);
        CHECK_FALSE(Trace::paused());
        CHECK_FALSE(boot::NinjaCapture::take(test.words));
        Trace::ReplayScope forward(false);
        t->event(Trace::List, {0, Trace::Init, 0});
        test.submit();
        auto batch = boot::NinjaCapture::take(test.words);
        REQUIRE(batch);
        CHECK(batch->covered);
    }
}

struct KamuiList {
    std::vector<Word> words{0x828c000au, 1, 2, 3, 0, 0, 0, 0, 0xe0000000, 1, 2, 3, 4, 5, 6,  7,
                            0xe0000000,  3, 4, 5, 6, 7, 8, 9, 0xf0000000, 5, 6, 7, 8, 9, 10, 11,
                            0,           0, 0, 0, 0, 0, 0, 0};
    Trace& t = *Trace::current();
    void write(Word count = 4) {
        const Word queue = 0xe0002000;
        t.event(Trace::Destination, {queue, count});
        for (Word i = 0; i < count; ++i) t.store(i * 32, queue + i * 32, words.data() + i * 8);
    }
    void transfer(Word pos = 0, Word count = 5) {
        t.begin_transfer();
        t.transfer(pos * 8, 0x0c000000 + pos * 32, count,
                   std::span{words}.first((pos + count) * 8));
    }
    auto render(Word base = 0, Word source = Trace::Active) {
        t.event(Trace::Render, {12, base, 0, base, source}, words);
        return boot::NinjaCapture::take(words);
    }
};

void offer_triangle(KamuiList& list, bool segmented = false) {
    auto& t = list.t;
    constexpr Word q = 0xe0002000;
    std::array<Word, 18> input;
    for (unsigned i = 0; i < 3; ++i)
        std::copy_n(list.words.data() + 9 + i * 8, 6, input.data() + i * 6);
    t.event(Trace::Destination, {q, segmented ? 1u : 4u});
    if (segmented) {
        t.event(Trace::Inputs, {q, 24, 1});
        t.store(0, q, list.words.data());
        t.event(Trace::Destination, {q + 32, 3});
    }
    t.event(Trace::Inputs, {q + (segmented ? 32u : 0u), 24, segmented ? 0u : 1u}, input);
    input.fill(0);
    for (unsigned i = segmented ? 1 : 0; i < 4; ++i)
        t.store(i * 32, q + i * 32, list.words.data() + i * 8);
}

TEST_CASE("Ninja submits the SDK vertices and restores the physical bindings after preview") {
    boot::NinjaCapture capture(Mode::Ninja);
    KamuiList list;
    auto& t = list.t;
    t.event(Trace::List, {0, Trace::Init, 0});
    offer_triangle(list);
    t.event(Trace::PreviewBegin);
    list.words[14] = 99;
    offer_triangle(list, true);
    list.transfer();
    auto preview = list.render();
    REQUIRE(preview);
    REQUIRE(preview->covered);
    CHECK_FALSE(preview->from_stream);
    CHECK(preview->vertices.at(0).color == 99);
    t.event(Trace::Restore, {0, 0, 11});
    t.event(Trace::PreviewDiscard);
    list.words[14] = 6;
    list.transfer(0, 2);
    list.transfer(2, 3);
    auto batch = list.render();
    REQUIRE(batch);
    REQUIRE(batch->covered);
    CHECK_FALSE(batch->from_stream);
    CHECK(batch->vertices.size() == 3);
    CHECK(batch->vertices.at(0).color == 6);
    CHECK(batch->vertices.at(0).offset_color == 0);  // not the stale SQ lane (7)
    CHECK(preview->vertices.at(0).color == 99);
    boot::NinjaFrames video;
    video.mode = Mode::Ninja;
    render::DisplayList ta;
    constexpr std::array groups{27u};
    for (unsigned i = 0; i < 66; ++i) {
        auto& frame = video.decode(ta, list.words, groups, batch.get());
        REQUIRE(video.using_commands());
        CHECK(frame.lists[2].at(0).sprite_group == 27);
    }
    CHECK(video.mismatch == 0);
    CHECK(video.fast == 64);
}

TEST_CASE("Ninja discards the entire candidate before drawing when SDK data cannot be proven") {
    boot::NinjaCapture capture(Mode::Ninja);
    KamuiList list;
    offer_triangle(list);
    SUBCASE("callback overwrites a vertex") {
        list.words[13] ^= 1;
    }
    SUBCASE("same length material change") {
        list.words[2] ^= 1;
    }
    SUBCASE("unknown sprite") {
        list.words[0] = 0xa200000a;
    }
    SUBCASE("unregistered replacement at the same physical address") {
        list.write();
    }
    SUBCASE("unowned PREF revokes the old command") {
        list.t.store(32, 0xe0000000, list.words.data() + 8);
    }
    SUBCASE("restore before DMA") {
        list.t.event(Trace::Restore, {0, 0, 9});
    }
    SUBCASE("host capture skipped during replay") {
        Trace::ReplayScope correct(true);
    }
    SUBCASE("input length is not a multiple of the stride") {
        list.t.event(Trace::Destination, {0xe0002000, 4});
        list.t.event(Trace::Inputs, {0xe0002000, 28, 1}, list.words);
        list.t.store(0, 0xe0002000, list.words.data());
    }
    list.transfer();
    auto batch = list.render();
    REQUIRE(batch);
    CHECK_FALSE(batch->covered);
    CHECK(batch->strips.empty());
    CHECK(batch->vertices.empty());
    boot::NinjaFrames video;
    video.mode = Mode::Ninja;
    render::DisplayList ta;
    CHECK(&video.decode(ta, list.words, {}, batch.get()) == &ta.frame());
    CHECK_FALSE(video.using_commands());
}

TEST_CASE("Ninja consumes post-projection vertices and clip intersections") {
    boot::NinjaCapture capture(Mode::Ninja);
    KamuiList list;
    constexpr Word q = 0xe0002000;
    auto& t = list.t;
    t.event(Trace::Destination, {q, 4});
    std::array<Word, 21> input{};
    for (unsigned i = 0; i < 3; ++i)
        std::copy_n(list.words.data() + 9 + i * 8, 6, input.data() + i * 7);
    SUBCASE("fully visible") {
        t.event(Trace::Projected, {q, 3, 0}, input);
        t.store(0, q, list.words.data());
    }
    SUBCASE("clipped") {
        input.fill(0);
        t.event(Trace::Projected, {q, 3, 1}, input);
        t.store(0, q, list.words.data());
        t.event(Trace::Clipped, {q, 3}, std::span{list.words}.subspan(8, 24));
    }
    for (unsigned i = 1; i < 4; ++i) t.store(i * 32, q + i * 32, list.words.data() + i * 8);
    list.transfer();
    const auto batch = list.render();
    REQUIRE(batch);
    CHECK(batch->covered);
    CHECK_FALSE(batch->from_stream);
    CHECK(batch->vertices.at(2).color == 10);
}

TEST_CASE("Ninja entry strips retain per-slot ownership and exact FIFO material checks") {
    boot::NinjaCapture capture(Mode::Ninja);
    KamuiList list;
    auto& t = list.t;
    constexpr Word q = 0xe0002000;
    Word offset = 0;
    bool split = false, revoke = false, changed = false, covered = true;
    list.words[0] |= 4u;  // TextureHEx uses all seven vertex words
    SUBCASE("single uninterrupted transfer") {}
    SUBCASE("CH2 splits after one vertex") {
        split = true;
    }
    SUBCASE("the strip crosses a command page") {
        offset = 253 * 32;
    }
    SUBCASE("late RAM edit changes the second colour") {
        changed = true;
        covered = false;
    }
    SUBCASE("TextureEx ignores edits to the stale lane") {
        list.words[0] &= ~4u;
        changed = true;
    }
    SUBCASE("unrelated PREF revokes an interior slot with identical data") {
        revoke = true;
        covered = false;
    }
    t.event(Trace::Destination, {q, 4});
    std::array<Word, 24> packed;
    std::copy_n(list.words.data() + 8, packed.size(), packed.data());
    if (!(list.words[0] & 4u))
        for (unsigned i = 7; i < packed.size(); i += 8) packed[i] = 0;
    t.event(Trace::Inputs, {q, 32, 1}, packed);
    packed.fill(0);
    std::array<Word, 260 * 8> ram{};
    std::copy_n(list.words.data(), 32, ram.data() + offset / 4);
    {
        Trace::Strip strip(reinterpret_cast<const std::uint8_t*>(ram.data()), q, 4);
        t.store(offset, q, list.words.data());
        REQUIRE(t.reserve_run(offset + 32, q + 32, 3));
    }
    if (changed)
        list.words[23] ^= 128;
    if (revoke)
        t.store(offset + 64, q + 64, list.words.data() + 16);
    if (split) {
        list.transfer(0, 2);
        list.transfer(2, 3);
    } else {
        t.begin_transfer();
        t.transfer(0, 0x0c000000 + offset, 5, list.words);
    }
    const auto batch = list.render();
    REQUIRE(batch);
    REQUIRE(batch->covered == covered);
    if (covered) {
        REQUIRE(batch->strips.size() == 1);
        CHECK(batch->strips.front().count == 3);
        CHECK(batch->vertices.at(1).color == 8);
        CHECK(batch->vertices.at(1).offset_color == (changed ? 0u : 9u));
    } else {
        CHECK(batch->vertices.empty());
        CHECK(batch->strips.empty());
    }
}

TEST_CASE("Ninja publishes prepared vertices only when the last PREF has committed") {
    boot::NinjaCapture capture(Mode::Ninja);
    KamuiList list;
    auto& t = list.t;
    constexpr Word q = 0xe0002000;
    REQUIRE(t.packs_strips());
    Word slot = 62;
    bool remap = false, mismatch = false, revoke = false, preview = false;
    SUBCASE("cross a bitmap word") {}
    SUBCASE("the header ends a command page") {
        slot = 255;
    }
    SUBCASE("the vertices straddle two pages") {
        slot = 253;
    }
    SUBCASE("prefix drained on remap, DMA arrives in two pieces") {
        remap = true;
    }
    SUBCASE("a second identical write revokes just the middle vertex") {
        revoke = true;
    }
    SUBCASE("the SDK source disagrees with guest RAM from the start") {
        mismatch = true;
    }
    SUBCASE("a preview submits the whole strip before the real timeline") {
        preview = true;
    }
    t.event(Trace::List, {0, Trace::Init, 0});
    t.event(Trace::Destination, {q, 4});
    std::array<Word, 24> packed;
    std::copy_n(list.words.data() + 8, packed.size(), packed.data());
    for (unsigned i = 7; i < packed.size(); i += 8) packed[i] = 0;
    if (mismatch)
        packed[14] ^= 1;
    std::array<Word, 260 * 8> ram{};
    std::copy_n(list.words.data(), 32, ram.data() + slot * 8);
    {
        Trace::Strip strip(reinterpret_cast<const std::uint8_t*>(ram.data()), q, 4,
                           std::as_bytes(std::span{packed}));
        t.store(slot * 32, q, list.words.data());
        if (remap) {
            t.store((slot + 1) * 32, q + 32, list.words.data() + 8);
            t.store(0, q + 64, list.words.data() + 16);
            t.store(32, q + 96, list.words.data() + 24);
        } else {
            REQUIRE(t.reserve_run((slot + 1) * 32, q + 32, 3));
        }
    }
    packed.fill(0);
    ram.fill(0);
    if (revoke)
        t.store((slot + 2) * 32, q + 64, list.words.data() + 16);
    const auto transfer = [&] {
        t.begin_transfer();
        if (remap) {
            t.transfer(0, 0x0c000000 + slot * 32, 2, std::span{list.words}.first(16));
            t.begin_transfer();
            t.transfer(16, 0x0c000000, 3, list.words);
        } else {
            t.transfer(0, 0x0c000000 + slot * 32, 5, list.words);
        }
        return list.render();
    };
    if (preview) {
        t.event(Trace::PreviewBegin);
        const auto batch = transfer();
        REQUIRE(batch);
        REQUIRE(batch->covered);
        t.event(Trace::Restore, {0, 0, 11});
        t.event(Trace::PreviewDiscard);
    }
    const auto batch = transfer();
    REQUIRE(batch);
    REQUIRE(batch->covered == (!revoke && !mismatch));
    if (batch->covered) {
        REQUIRE(batch->vertices.size() == 3);
        CHECK(batch->vertices[1].color == 8);
        CHECK(batch->vertices[1].offset_color == 0);
    } else {
        CHECK(batch->vertices.empty());
        CHECK(batch->strips.empty());
    }
}

TEST_CASE("Ninja invalidates earlier strips when the rest of a list cannot be proven") {
    boot::NinjaCapture capture(Mode::Ninja);
    KamuiList list;
    auto& t = list.t;
    offer_triangle(list);
    list.transfer(0, 4);
    auto reason = boot::NinjaIssue::Mismatch;
    SUBCASE("every word of a second, valid SDK strip was cleared before the next DMA") {
        offer_triangle(list);
        list.words.resize(72, 0);
        t.begin_transfer();
        t.transfer(32, 0x0c000000, 5, list.words);
    }
    SUBCASE("one more packet than the per-submit budget") {
        constexpr Word packet_count = 131073;
        std::vector<Word> oversized(packet_count * 8);
        std::copy(list.words.begin(), list.words.end(), oversized.begin());
        list.words.swap(oversized);
        list.transfer(4, packet_count - 4);
        reason = boot::NinjaIssue::Capacity;
    }
    SUBCASE("an unregistered drawing site in the middle of the list") {
        t.event(Trace::Gap, {71, 5, 0x0c001234});
        list.transfer(4, 1);
        reason = boot::NinjaIssue::Gap;
    }
    const auto batch = list.render();
    REQUIRE(batch);
    CHECK_FALSE(batch->covered);
    CHECK(batch->strips.empty());
    CHECK(batch->vertices.empty());
    CHECK(batch->issue == reason);
    boot::NinjaFrames video;
    video.mode = Mode::Ninja;
    render::DisplayList ta;
    const auto& frame = video.decode(ta, list.words, {}, batch.get());
    CHECK(&frame == &ta.frame());
    CHECK(frame.vertices.size() == 3);
    CHECK_FALSE(video.using_commands());
}

TEST_CASE("Ninja rechecks guest data after the CH2 first-data callback") {
    using Core = pvr::Core;
    using Bus = holly::SysBlock;
    System sys;
    auto& mem = sys.memory;
    Core core(sys.sched, sys.holly, sys.spg, mem);
    sh4::Dmac dmac(mem);
    Bus sb(dmac, sys.holly, mem, core);
    mem.map_p4(sh4::Dmac::kBase, sh4::Dmac::kEnd, &dmac);
    mem.map_mmio(Bus::kBase, Bus::kEnd, &sb);
    boot::NinjaCapture capture(Mode::Ninja);
    KamuiList list;
    core.write(Core::kRegBase + Core::kTaListInit, 0x80000000, 4);
    constexpr Word src = 0x0c000000;
    for (Word i = 0; i < list.words.size(); ++i) mem.write32(src + i * 4, list.words[i]);
    offer_triangle(list);
    bool covered = false;
    SUBCASE("overwrite the next colour") {
        core.on_first_ta_data = [&] { mem.write32(src + 14 * 4, 0x4321); };
        list.words[14] = 0x4321;
    }
    SUBCASE("write to an unused lane") {
        core.on_first_ta_data = [&] { mem.write32(src + 15 * 4, 0x1234); };
        list.words[15] = 0x1234;
        covered = true;
    }
    mem.write32(0xffa00020, src);
    mem.write32(0xffa00028, 5);
    mem.write32(0xffa0002c, 0x1201);
    mem.write32(0xffa00040, 0x8201);
    mem.write32(0xa05f6800, Core::kFifoBase);
    mem.write32(0xa05f6804, 5 * 32);
    mem.write32(0xa05f6808, 1);
    REQUIRE(sys.holly.raised(holly::Irq::Ch2Dma));
    REQUIRE(core.ta.stream == list.words);
    const auto batch = list.render();
    REQUIRE(batch);
    CHECK(batch->covered == covered);
    boot::NinjaFrames video;
    video.mode = Mode::Ninja;
    render::DisplayList ta;
    CHECK(video.decode(ta, list.words, {}, batch.get()).vertices.at(0).base == list.words[14]);
    CHECK(video.using_commands() == covered);
}

TEST_CASE("Kamui indexes the actual FIFO after first-data callbacks on both transfer paths") {
    using Core = pvr::Core;
    using Bus = holly::SysBlock;
    System sys;
    auto& mem = sys.memory;
    Core core(sys.sched, sys.holly, sys.spg, mem);
    mem.map_mmio(Core::kFifoBase, Core::kFifoEnd, &core);
    boot::NinjaCapture capture(Mode::Kamui);
    KamuiList list;
    core.write(Core::kRegBase + Core::kTaListInit, 0x80000000, 4);
    Word callbacks = 0;
    SUBCASE("direct PREF latches a changed header") {
        constexpr Word queue = 0xe0002000;
        mem.write32(0xff000038u, 4u << 2);
        mem.write32(0xff00003cu, 4u << 2);
        list.t.event(Trace::Destination, {queue, 4});
        core.on_first_ta_data = [&] {
            ++callbacks;
            mem.write32(queue + 4, 0x4321);
        };
        for (Word i = 0; i < 5; ++i) {
            for (Word j = 0; j < 8; ++j) mem.write32(queue + i * 32 + j * 4, list.words[i * 8 + j]);
            mem.sq_flush(queue + i * 32);
        }
        list.words[1] = 0x4321;
    }
    SUBCASE("CH2 latches a changed vertex but preserves the first packet") {
        struct Restore {
            ~Restore() { Bus::set_ta_ram_dma_enabled(false); }
        } restore;
        SUBCASE("per-word bus") {
            Bus::set_ta_ram_dma_enabled(false);
        }
        SUBCASE("RAM burst") {
            Bus::set_ta_ram_dma_enabled(true);
        }
        sh4::Dmac dmac(mem);
        Bus sb(dmac, sys.holly, mem, core);
        mem.map_p4(sh4::Dmac::kBase, sh4::Dmac::kEnd, &dmac);
        mem.map_mmio(Bus::kBase, Bus::kEnd, &sb);
        constexpr Word src = 0x0c000000;
        for (Word i = 0; i < list.words.size(); ++i) mem.write32(src + i * 4, list.words[i]);
        list.write();
        core.on_first_ta_data = [&] {
            ++callbacks;
            mem.write32(src + 4, 0x9999);
            mem.write32(src + 14 * 4, 0x4321);
        };
        mem.write32(0xffa00020, src);
        mem.write32(0xffa00028, 5);
        mem.write32(0xffa0002c, 0x1201);
        mem.write32(0xffa00040, 0x8201);
        mem.write32(0xa05f6800, Core::kFifoBase);
        mem.write32(0xa05f6804, 5 * 32);
        mem.write32(0xa05f6808, 1);
        CHECK(sys.holly.raised(holly::Irq::Ch2Dma));
        list.words[14] = 0x4321;
    }
    REQUIRE(callbacks == 1);
    REQUIRE(core.ta.stream == list.words);
    std::shared_ptr<const boot::NinjaBatch> commands;
    std::vector<Word> job;
    core.on_render = [&](const auto& stream) {
        commands = boot::NinjaCapture::take(stream);
        job = stream;
        CHECK_FALSE(boot::NinjaCapture::take(stream));
    };
    core.write(Core::kRegBase + Core::kStartRender, 1, 4);
    REQUIRE(commands);
    REQUIRE(commands->covered);
    REQUIRE(commands->from_stream);
    CHECK(commands->strips.at(0).material[1] == job[1]);
    CHECK(core.ta.stream.empty());
    boot::NinjaFrames video;
    video.mode = Mode::Kamui;
    render::DisplayList ta;
    CHECK(video.decode(ta, job, {}, commands.get()).vertices.at(0).base == job[14]);
    CHECK(video.using_commands());
    CHECK(video.mismatch == 0);
}

TEST_CASE("Kamui commands cross DMA and list boundaries without rereading guest vertices") {
    boot::NinjaCapture capture(Mode::Kamui);
    KamuiList list;
    list.t.event(Trace::List, {32, Trace::Init, 0});
    list.write();
    list.transfer(0, 2);
    list.transfer(2, 3);
    list.t.event(Trace::List, {64, Trace::Init, 40});
    const auto old = list.words;
    list.words[14] = 22;
    list.write();
    list.transfer();
    auto active = list.render(64);
    REQUIRE(active);
    REQUIRE(active->covered);
    REQUIRE(active->from_stream);
    const auto active_job = list.words;
    list.words = old;
    auto saved = list.render(32, Trace::Saved);
    REQUIRE(saved);
    REQUIRE(saved->covered);
    REQUIRE(saved->strips.size() == 1);
    CHECK(saved->vertices.empty());
    CHECK(saved->from_stream);
    CHECK(saved->strips.front().count == 3);
    boot::NinjaFrames video;
    video.mode = Mode::Kamui;
    render::DisplayList ta;
    constexpr std::array groups{17u};
    for (int i = 0; i < 2; ++i) {
        auto& frame = video.decode(ta, old, groups, saved.get());
        CHECK(video.using_commands());
        CHECK(frame.lists[2].at(0).sprite_group == 17);
        CHECK(frame.vertices.at(0).base == 6);
    }
    CHECK(video.fast == 1);
    CHECK(video.mismatch == 0);
    CHECK(video.decode(ta, active_job, groups, active.get()).vertices.at(0).base == 22);
    CHECK(video.using_commands());
    list.transfer();
    auto reused = list.render(64);
    REQUIRE(reused);
    CHECK_FALSE(reused->covered);
}

TEST_CASE("Kamui accepts immediate FIFO control packets but never assumes their vertices") {
    boot::NinjaCapture capture(Mode::Kamui);
    KamuiList list;
    list.write();
    constexpr std::array<Word, 8> setup{0x808c0002};
    constexpr std::array<Word, 8> end{};
    list.t.event(Trace::Direct, {0, 0xe0000000}, setup);
    list.words.insert(list.words.begin(), setup.begin(), setup.end());
    list.t.begin_transfer();
    list.t.transfer(8, 0x0c000000, 4, std::span{list.words}.first(40));
    list.t.event(Trace::Direct, {40, 0xe0000000}, end);
    auto batch = list.render();
    REQUIRE(batch);
    REQUIRE(batch->covered);
    CHECK(batch->strips.at(0).header == 8);
    list.t.event(Trace::Direct, {0, 0xe0000000}, setup);
    for (Word i = 8; i < list.words.size(); i += 8)
        list.t.event(Trace::Direct, {i, 0xe0000000}, std::span{list.words}.subspan(i, 8));
    auto direct = list.render();
    REQUIRE(direct);
    CHECK_FALSE(direct->covered);
}

TEST_CASE("Kamui accepts a registered FIFO strip only at the exact SDK cursor") {
    boot::NinjaCapture capture(Mode::Kamui);
    KamuiList list;
    const Word queue = 0xe1000020;
    bool accepted = false;
    Word bursts = 4, offset = 0;
    SUBCASE("complete strip") {
        accepted = true;
    }
    SUBCASE("wrong queue alias") {
        offset = 0x01000000;
    }
    SUBCASE("cursor exhausted before last vertex") {
        bursts = 3;
    }
    list.t.event(Trace::Destination, {queue, bursts});
    for (Word i = 0; i < 32; i += 8)
        list.t.event(Trace::Direct, {i, queue + offset + i * 4},
                     std::span{list.words}.subspan(i, 8));
    list.transfer(4, 1);
    auto batch = list.render();
    REQUIRE(batch);
    CHECK(batch->covered == accepted);
    CHECK(batch->strips.size() == (accepted ? 1u : 0u));
}

TEST_CASE("Kamui retains independent strips sharing a header across a RAM mirror") {
    boot::NinjaCapture capture(Mode::Kamui);
    KamuiList list;
    const auto source = list.words;
    list.words.insert(list.words.begin() + 32, source.begin() + 8, source.begin() + 32);
    constexpr Word queue = 0xe0000000;
    constexpr Word start = 0x1000000 - 64;
    list.t.event(Trace::Destination, {queue, 7});
    for (Word i = 0; i < 7; ++i) {
        const auto slot = (start + i * 32) & 0xffffff;
        const auto* src = list.words.data() + i * 8;
        list.t.store(slot, queue + i * 32, src);
    }
    list.t.begin_transfer();
    list.t.transfer(0, 0x0c000000 + start, 8, list.words);
    auto batch = list.render();
    REQUIRE(batch);
    REQUIRE(batch->covered);
    REQUIRE(batch->strips.size() == 2);
    CHECK(batch->strips[1].first == 32);
    CHECK(batch->strips[1].header == 0);
    boot::NinjaFrames video;
    video.mode = Mode::Kamui;
    render::DisplayList ta;
    const auto& frame = video.decode(ta, list.words, {}, batch.get());
    CHECK(frame.strips == 2);
    CHECK(video.mismatch == 0);
    CHECK(video.using_commands());
}

TEST_CASE("Kamui can span CH2 and direct SQ within a strip across independent audit intervals") {
    boot::NinjaCapture capture(Mode::Kamui);
    KamuiList list;
    boot::NinjaFrames video, audit;
    video.mode = Mode::Kamui;
    audit.mode = Mode::Verify;
    render::DisplayList ta, reference;
    constexpr Word queue = 0xe0001000;
    for (Word frame = 0; frame < 131; ++frame) {
        // One material, two strips of different lengths, one EOL. Vary
        // both the end markers and transfer boundaries on every frame.
        auto& words = list.words;
        words.resize(8);
        const Word first = 3 + frame % 17, total = first + 3 + frame % 11;
        for (Word i = 1; i <= total; ++i)
            words.insert(words.end(), {i == first || i == total ? 0xf0000000u : 0xe0000000u,
                                       0x3f800000u, 0, 0x40000000u, 0, 0, frame * 100 + i, i});
        words.resize(words.size() + 8);
        const auto data = std::span{words};
        auto& t = list.t;
        t.event(Trace::Destination, {queue, total + 1});
        Word pos = 0;
        while (pos <= total) {
            const Word count = std::min(1u + (frame + pos) % 6, total + 1 - pos);
            for (Word i = pos; i < pos + count; ++i)
                t.store(i * 32, queue + i * 32, words.data() + i * 8);
            list.transfer(pos, count);
            pos += count;
            if (pos <= total) {
                t.begin_transfer();
                t.direct(pos * 8, queue + pos * 32, data.first((pos + 1) * 8));
                ++pos;
            }
        }
        t.begin_transfer();
        t.direct(pos * 8, queue + pos * 32, data);
        auto batch = list.render();
        REQUIRE(batch);
        REQUIRE(batch->covered);
        REQUIRE(batch->from_stream);
        REQUIRE(batch->strips.size() == 2);
        CHECK(batch->strips[0].count == first);
        CHECK(batch->strips[1].first == (first + 1) * 8);
        const std::array groups{frame + 1};
        audit.decode(reference, data, groups, batch.get());
        const auto& output = video.decode(ta, data, groups, batch.get());
        REQUIRE(video.using_commands());
        CHECK(output.vertices.at(first).base == frame * 100 + first + 1);
        CHECK(output.lists[2].at(1).sprite_group == frame + 1);
    }
    CHECK(audit.matched == 131);
    CHECK(audit.mismatch == 0);
    CHECK(video.fast == 128);
    CHECK(video.mismatch == 0);
}

TEST_CASE("Discarding preview restores the exact Kamui fork and leaves published jobs immutable") {
    boot::NinjaCapture capture(Mode::Kamui);
    KamuiList list;
    auto& t = list.t;
    list.write();
    list.transfer(0, 2);
    t.event(Trace::PreviewBegin);
    list.words[22] = 42;
    list.transfer(2, 3);
    auto preview = list.render();
    REQUIRE(preview);
    REQUIRE(preview->covered);
    const auto preview_job = list.words;
    list.words[22] = 8;
    bool exact = false;
    SUBCASE("discard paired with the correct active bank") {
        t.event(Trace::Restore, {0, 16, 11});
        exact = true;
    }
    SUBCASE("a different bank") {
        t.event(Trace::Restore, {32, 16, 11});
    }
    SUBCASE("same bank with a different active list length") {
        t.event(Trace::Restore, {0, 8, 11});
    }
    SUBCASE("missing device restore") {
        list.write();
        CHECK(t.owned(0));
    }
    SUBCASE("actual history rewind between preview and discard") {
        t.event(Trace::Restore, {0, 16, 11});
        t.event(Trace::Restore, {0, 16, 10});
    }
    t.event(Trace::PreviewDiscard);
    CHECK_FALSE(t.owned(0));
    CHECK(t.owned(2) == exact);
    list.transfer(2, 3);
    auto forward = list.render();
    REQUIRE(forward);
    CHECK(forward->covered == exact);
    boot::NinjaFrames video;
    video.mode = Mode::Kamui;
    render::DisplayList ta;
    CHECK(video.decode(ta, preview_job, {}, preview.get()).vertices.at(1).base == 42);
    CHECK(video.using_commands());
    if (exact) {
        CHECK(video.decode(ta, list.words, {}, forward.get()).vertices.at(1).base == 8);
        CHECK(video.using_commands());
    }
}

TEST_CASE("Ninja direct FIFO vertices use the SDK cursor without manufacturing RAM slots") {
    boot::NinjaCapture capture(Mode::Ninja);
    KamuiList list;
    auto& t = list.t;
    constexpr Word q = 0xe1000020;
    std::array<Word, 18> input;
    for (unsigned i = 0; i < 3; ++i)
        std::copy_n(list.words.data() + 9 + i * 8, 6, input.data() + i * 6);
    t.event(Trace::Destination, {q, 4});
    bool ok = false;
    SUBCASE("immediate FIFO and CH2 EOL") {
        t.event(Trace::Inputs, {q, 24, 1}, input);
        ok = true;
    }
    SUBCASE("different SDK cursor") {
        t.event(Trace::Inputs, {q + 32, 24, 1}, input);
    }
    SUBCASE("mismatched endpoint") {
        t.event(Trace::Inputs, {q, 24, 1}, input);
        list.words[24] = 0;
    }
    SUBCASE("unregistered SDK") {}
    for (unsigned i = 0; i < 4; ++i) {
        t.begin_transfer();
        t.direct(i * 8, q + i * 32, std::span{list.words}.first(i * 8 + 8));
        CHECK_FALSE(t.owned(i));
    }
    list.transfer(4, 1);
    auto batch = list.render();
    REQUIRE(batch);
    CHECK(batch->covered == ok);
    CHECK_FALSE(batch->from_stream);
    if (ok) {
        REQUIRE(batch->vertices.size() == 3);
        CHECK(batch->vertices[2].color == 10);
        CHECK(batch->vertices[2].offset_color == 0);
    }
}

TEST_CASE("Kamui never aliases a same-length ISP bank hidden by a replay") {
    boot::NinjaCapture capture(Mode::Kamui);
    KamuiList list;
    auto& t = list.t;
    t.event(Trace::List, {32, Trace::Init, 0});
    {
        Trace::ReplayScope pause(true);
    }
    bool synchronized = false;
    SUBCASE("active submit discloses the new base") {
        CHECK_FALSE(list.render(64)->covered);
        synchronized = true;
    }
    SUBCASE("clear alone cannot establish the base") {
        t.event(Trace::List, {0, Trace::Clear, 0});
    }
    list.write();
    list.transfer();
    t.event(Trace::List, {96, Trace::Init, 40});
    auto stale = list.render(32, Trace::Saved);
    REQUIRE(stale);
    CHECK_FALSE(stale->covered);
    auto moved = list.render(64, Trace::Saved);
    REQUIRE(moved);
    CHECK(moved->covered == synchronized);
}

TEST_CASE("Kamui hands the entire submission back to TA on stale or unsupported data") {
    boot::NinjaCapture capture(Mode::Kamui);
    KamuiList list;
    auto& t = list.t;
    list.write();
    SUBCASE("a callback overwrote a marked source during CH2") {
        t.event(Trace::Destination, {0xe0004000, 2});
        t.begin_transfer();
        t.store(32, 0xe0004000, list.words.data() + 8);
        CHECK_FALSE(t.owned(1));
        t.store(64, 0xe0004020, list.words.data() + 16);
        CHECK_FALSE(t.owned(2));
        t.transfer(0, 0x0c000000, 5, list.words);
    }
    SUBCASE("a callback reopened the same bank during CH2") {
        t.begin_transfer();
        t.event(Trace::List, {0, Trace::Init, 0});
        t.transfer(0, 0x0c000000, 5, list.words);
    }
    SUBCASE("nested transfer consumed part of the source") {
        t.begin_transfer();
        list.transfer(0, 2);
        t.transfer(0, 0x0c000000, 5, list.words);
    }
    SUBCASE("unobserved packet in the FIFO during CH2") {
        t.begin_transfer();
        t.transfer(0, 0x0c000000, 4, list.words);
    }
    SUBCASE("callback replaced a pending vertex with a control packet") {
        t.begin_transfer();
        list.words[16] = 0;
        t.transfer(0, 0x0c000000, 5, list.words);
    }
    SUBCASE("another PREF overwrote one SDK burst") {
        t.store(32, 0xe0004000, list.words.data() + 8);
        list.transfer();
    }
    SUBCASE("interleaved sprite command") {
        list.words[0] = 0xa200000a;
        list.transfer();
    }
    SUBCASE("partial DMA") {
        list.transfer(0, 3);
    }
    SUBCASE("restore between transfer and display") {
        list.transfer();
        t.event(Trace::Restore, {0, 40, 11});
    }
    SUBCASE("replay across a held frame") {
        list.transfer();
        Trace::ReplayScope pause(true);
        REQUIRE_FALSE(Trace::current());
    }
    auto batch = list.render();
    REQUIRE(batch);
    CHECK_FALSE(batch->covered);
    CHECK(batch->strips.empty());
    CHECK_FALSE(batch->from_stream);
    boot::NinjaFrames video;
    video.mode = Mode::Kamui;
    render::DisplayList ta;
    CHECK(&video.decode(ta, list.words, {}, batch.get()) == &ta.frame());
}
}  // namespace
