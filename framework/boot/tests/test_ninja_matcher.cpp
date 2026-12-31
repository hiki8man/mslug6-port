#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <span>
#include <vector>

#include "dream/render/display_list.h"

#include "doctest.h"
#include "video/ninja_matcher.h"

namespace {
using namespace dream;
using Trace = pvr::DrawTrace;
using Issue = boot::NinjaIssue;
using Word = std::uint32_t;
using Burst = std::array<Word, 8>;
using Vertex = native::sdk::Vertex;

constexpr Word queue = 0xe0002000;
constexpr Word ram_base = 0x0c000000;
constexpr Burst header{0x828c000a, 1, 2, 3};
constexpr Burst a{0xe0000000, 0, 0x80000000, 0x7fc10001, 4, 5, 6, 0};
constexpr Burst b{0xe0000000, 1, 2, 3, 4, 5, 7, 0};
constexpr Burst c{0xf0000000, 2, 3, 4, 4, 5, 8, 0};
constexpr std::array triangle{header, a, b, c};
constexpr std::array input{Vertex{0, 0x80000000, 0x7fc10001, 4, 5, 6, 0},
                           Vertex{1, 2, 3, 4, 5, 7, 0}, Vertex{2, 3, 4, 4, 5, 8, 0}};

struct Run {
    boot::NinjaMatcher matcher;

    void emit(Trace::Event tag, std::initializer_list<Word> m,
              std::span<const std::byte> data = {}) {
        // Even naturally word-sized payloads may arrive at unaligned addresses.
        std::vector<std::byte> bytes{std::byte{0}};
        bytes.insert(bytes.end(), data.begin(), data.end());
        matcher.event(tag, {m.begin(), m.size()}, std::span{bytes}.subspan(1));
    }

    void request(Word format, Word bursts, std::span<const Vertex> vertices = input) {
        emit(Trace::Request, {7, 5, 8, format, static_cast<Word>(vertices.size()), 0x8c000000, 0},
             std::as_bytes(vertices));
        emit(Trace::Destination, {queue, bursts});
    }

    void send(Word first, std::span<const Burst> packets, bool direct = true, Word start = 0) {
        for (const auto& p : packets) {
            emit(direct ? Trace::Direct : Trace::Store, {first, queue + 32 * start},
                 std::as_bytes(std::span{p}));
            first += direct ? 8u : 32u;
            ++start;
        }
    }

    void draw(Word first = 0, bool direct = true, std::span<const Burst> packets = triangle) {
        request(0, static_cast<Word>(packets.size()));
        emit(Trace::Outcome, {5});  // Budget fallback. AOT writes after the decision.
        send(first, packets, direct);
    }

    std::shared_ptr<const boot::NinjaBatch> render(std::span<const Burst> data = triangle,
                                                   Word base = 0,
                                                   Trace::Source source = Trace::Active) {
        emit(Trace::Render, {11, base, 0, base, source}, std::as_bytes(data));
        auto result = matcher.take();
        REQUIRE(result.get() != nullptr);
        CHECK(matcher.take().get() == nullptr);
        return result;
    }
};

TEST_CASE("Ninja verifies active words at request, PREF, DMA and Render") {
    Run r;
    auto sq = triangle;
    auto ta = triangle;
    Issue issue = Issue::None;
    Word problem = 0;
    bool invalidate = false;
    SUBCASE("inactive SQ residue") {
        sq[3][7] = 31;
        ta[3][7] = 123;
    }
    SUBCASE("SDK differs from SQ") {
        sq[2][6] = 999;
        issue = Issue::Mismatch;
        problem = 22;
    }
    SUBCASE("ordinary RAM store changes a vertex before DMA") {
        ++ta[3][2];
        issue = Issue::Mismatch;
        problem = 26;
    }
    SUBCASE("ordinary RAM store changes the material before DMA") {
        ++ta[0][3];
        issue = Issue::Mismatch;
        problem = 3;
    }
    SUBCASE("ordinary RAM store changes the strip boundary") {
        ta[1][0] = c[0];
        issue = Issue::Mismatch;
        problem = 8;
    }
    SUBCASE("another SQ writer invalidates an earlier version") {
        invalidate = true;
        issue = Issue::NoOrigin;
        problem = 16;
    }
    r.draw(0, false, sq);
    if (invalidate)
        r.emit(Trace::Invalidate, {64});
    r.emit(Trace::Dma, {0, ram_base + 0x01000000, 4});
    const auto out = r.render(ta);
    CHECK(out->issue == issue);
    CHECK(out->problem_word == problem);
    CHECK(out->serial == 1);
    CHECK(out->words == 32);
    CHECK(out->frame == 11);
    if (issue == Issue::None) {
        CHECK(out->covered);
        REQUIRE(out->vertices.size() == 3);
        CHECK(out->vertices[0].y == 0x80000000);
        CHECK(out->vertices[0].z == 0x7fc10001);
        CHECK(out->vertices[2].offset_color == 0);
    } else {
        CHECK_FALSE(out->covered);
        CHECK(out->strips.empty());
        CHECK(out->vertices.empty());
    }
    r.emit(Trace::Dma, {0, ram_base, 4});
    CHECK(r.render()->issue == Issue::NoOrigin);
    r.draw();
    CHECK(r.render()->issue == Issue::None);
}

TEST_CASE("Ninja follows actual list generations, independent of frame numbers") {
    Run r;
    r.draw();
    r.emit(Trace::List, {64, Trace::Init, 32});
    r.draw();
    SUBCASE("take Saved first") {
        const auto saved = r.render(triangle, 0, Trace::Saved);
        REQUIRE(saved->issue == Issue::None);
        CHECK(r.render(triangle, 64)->issue == Issue::None);
        r.emit(Trace::Reset, {});
        REQUIRE(saved->vertices.size() == 3);
        CHECK(saved->vertices[2].color == 8);
    }
    SUBCASE("take Active first") {
        CHECK(r.render(triangle, 64)->issue == Issue::None);
        CHECK(r.render(triangle, 0, Trace::Saved)->issue == Issue::None);
    }
    SUBCASE("taking Active erases a saved list at the same base") {
        r.emit(Trace::List, {0, Trace::Init, 32});
        r.draw();
        CHECK(r.render()->issue == Issue::None);
        CHECK(r.render(triangle, 0, Trace::Saved)->issue == Issue::NoOrigin);
        CHECK(r.render(triangle, 64, Trace::Saved)->issue == Issue::None);
    }
    SUBCASE("same-base nonempty Init replaces old Saved") {
        r.emit(Trace::List, {0, Trace::Init, 32});
        auto replacement = triangle;
        ++replacement[0][1];
        r.draw(0, true, replacement);
        r.emit(Trace::List, {0, Trace::Init, 32});
        r.emit(Trace::List, {32, Trace::Init, 0});
        CHECK(r.render(replacement, 0, Trace::Saved)->issue == Issue::None);
    }
    SUBCASE("Clear drops just Active") {
        r.emit(Trace::List, {0, Trace::Clear, 0});
        CHECK(r.render(triangle, 64)->issue == Issue::NoOrigin);
        CHECK(r.render(triangle, 0, Trace::Saved)->issue == Issue::None);
    }
    SUBCASE("restore loses both old lists and RAM versions") {
        r.draw(0, false);
        r.emit(Trace::Restore, {64, 32, 7});
        CHECK(r.render(triangle, 0, Trace::Saved)->issue == Issue::Restore);
        CHECK(r.render(triangle, 64)->issue == Issue::Restore);
        r.emit(Trace::Dma, {0, ram_base, 4});
        CHECK(r.render(triangle, 64)->issue == Issue::NoOrigin);
        r.draw();
        CHECK(r.render(triangle, 64)->issue == Issue::None);
    }
}

TEST_CASE("Ninja uses DMA order and compares format-specific lanes") {
    Run r;
    auto hex = triangle;
    auto textured = input;
    hex[0][0] |= 4;
    textured[1].offset_color = hex[2][7] = 0xaabbccdd;
    r.request(1, 4, textured);
    r.send(0, hex, false);
    r.emit(Trace::Outcome, {1});

    auto poly = triangle;
    auto plain = input;
    poly[0][0] = 0x80000002;
    for (auto& v : plain) v.u = v.v = 0;
    r.request(2, 4, plain);
    r.send(128, poly, false);
    r.emit(Trace::Outcome, {1});
    r.emit(Trace::Dma, {0, ram_base + 128, 4});
    r.emit(Trace::Dma, {32, ram_base, 4});
    std::array ta{poly[0], poly[1], poly[2], poly[3], hex[0], hex[1], hex[2], hex[3]};
    SUBCASE("polygon preserves inactive SQ residue") {
        ++ta[0][3];
        ++ta[2][4];
        ++ta[2][5];
        ++ta[2][7];
        const auto out = r.render(ta);
        REQUIRE(out->issue == Issue::None);
        REQUIRE(out->strips.size() == 2);
        CHECK(out->strips[0].material[3] == poly[0][3]);
        CHECK(out->strips[1].header == 32);
        REQUIRE(out->vertices.size() == 6);
        CHECK(out->vertices[1].u == 0);
        CHECK(out->vertices[4].offset_color == 0xaabbccdd);
    }
    SUBCASE("the offset color is active on TextureHEx") {
        ++ta[6][7];
        const auto out = r.render(ta);
        CHECK(out->issue == Issue::Mismatch);
        CHECK(out->problem_word == 55);
        CHECK(out->strips.empty());
    }
}

TEST_CASE("Ninja preserves both neighbours when a middle SQ burst is removed") {
    Run r;
    r.draw(0, false);
    SUBCASE("partial DMA consumes only the transferred version") {
        r.emit(Trace::Dma, {0, ram_base + 64, 1});
        r.emit(Trace::List, {0, Trace::Clear, 0});
    }
    SUBCASE("an unowned SQ write invalidates even identical bytes") {
        r.send(64, std::span{triangle}.subspan(2, 1), false);
    }
    SUBCASE("explicit invalidation") {
        r.emit(Trace::Invalidate, {64});
    }
    // A lone, still-owned final vertex is incomplete. A lost tail would have no origin.
    r.emit(Trace::Dma, {0, ram_base + 96, 1});
    CHECK(r.render(std::span{triangle}.last(1))->issue == Issue::Incomplete);
    r.emit(Trace::Dma, {0, ram_base, 4});
    const auto out = r.render();
    CHECK(out->issue == Issue::NoOrigin);
    CHECK(out->problem_word == 16);
}

TEST_CASE("Ninja split DMA keeps the original request identity across SQ rewrites") {
    Run r;
    r.draw(0, false);
    r.emit(Trace::Dma, {0, ram_base, 2});
    SUBCASE("untouched suffix") {
        r.emit(Trace::Dma, {16, ram_base + 64, 1});
        r.emit(Trace::Dma, {24, ram_base + 96, 1});
        CHECK(r.render()->covered);
    }
    SUBCASE("the new request has identical vertex bytes and ordinals") {
        r.draw(0, false);
        r.emit(Trace::Dma, {16, ram_base + 64, 2});
        const auto out = r.render();
        CHECK(out->issue == Issue::NoOrigin);
        CHECK(out->problem_word == 16);
        CHECK(out->vertices.empty());
    }
}

TEST_CASE("Ninja follows gaps and adjacent requests in one DMA across a RAM mirror") {
    Run r;
    constexpr Word edge = 0x01000000;
    r.request(0, 4);
    r.send(edge - 64, std::span{triangle}.first(2), false);
    r.send(0, std::span{triangle}.last(2), false, 2);
    r.emit(Trace::Outcome, {1});
    r.draw(64, false);
    r.emit(Trace::Dma, {0, ram_base + edge - 96, 10});
    const std::array ta{Burst{}, header, a, b, c, header, a, b, c, Burst{}};
    const auto out = r.render(ta);
    REQUIRE(out->issue == Issue::None);
    CHECK(out->covered);
    REQUIRE(out->strips.size() == 2);
    CHECK(out->strips[0].header == 8);
    CHECK(out->strips[1].header == 40);
    r.emit(Trace::Dma, {0, ram_base, 1});
    CHECK(r.render(std::span{triangle}.subspan(2, 1))->issue == Issue::NoOrigin);
}

TEST_CASE("Ninja recycles clipped vertices while saved and pending DMA draws stay live") {
    Run r;
    r.draw();
    r.emit(Trace::List, {64, Trace::Init, 32});
    auto pending = input;
    auto packets = triangle;
    pending[1].x = packets[2][1] = 123;
    r.request(0, 4, pending);
    r.send(0, packets, false);
    r.emit(Trace::Outcome, {1});

    // Fill the pool with draws that shrink to one strip. Consume alternate draws
    // so the next input is larger than any individual hole or the unused tail.
    const std::vector<Vertex> source(4096, input[0]);
    const auto expected = [](Word offset) {
        auto ta = triangle;
        ta[1][1] = offset;
        return ta;
    };
    const auto store_clip = [&](Word offset, Word count) {
        const auto vertices = std::span{source}.first(count);
        const auto ta = expected(offset);
        const auto clipped = std::span{ta}.last(3);
        r.request(3, count + 1, vertices);
        r.emit(Trace::Projected, {queue, count, 1}, std::as_bytes(vertices));
        r.send(offset, std::span{ta}.first(1), false);
        r.emit(Trace::Clipped, {queue, 3}, std::as_bytes(clipped));
        r.send(offset + 32, clipped, false, 1);
        r.emit(Trace::Outcome, {1});
    };
    const auto consume = [&](Word offset) {
        r.emit(Trace::Dma, {0, ram_base + offset, 4});
        REQUIRE(r.render(expected(offset), 64)->covered);
    };
    for (Word i = 1; i <= 63; ++i) store_clip(i * 128, 2048);
    for (Word i = 2; i <= 62; i += 2) consume(i * 128);
    store_clip(64 * 128, 4096);
    consume(64 * 128);
    for (Word i = 1; i <= 63; i += 2) consume(i * 128);

    // Different size classes can cumulatively outgrow the retained pool
    // without ever exceeding the live vertex budget.
    for (Word i = 1; i <= 110; ++i) store_clip(i * 128, 1025);
    for (Word i = 1; i <= 110; ++i) consume(i * 128);

    r.emit(Trace::Dma, {0, ram_base, 4});
    const auto out = r.render(packets, 64);
    REQUIRE(out->issue == Issue::None);
    REQUIRE(out->vertices.size() == 3);
    CHECK(out->vertices[1].x == 123);
    CHECK(r.render(triangle, 0, Trace::Saved)->covered);
}

TEST_CASE("Ninja native commands respect physical versions across page and DMA boundaries") {
    Run r;
    constexpr Word pos = 65536 - 64;
    auto sq = triangle;
    auto ta = triangle;
    Issue expected = Issue::None;
    Word problem = 0;
    bool replace = false;
    SUBCASE("unused residue") {
        sq[2][7] = 111;
        ta[2][7] = 222;
    }
    SUBCASE("SDK to SQ mismatch") {
        ++sq[2][6];
        expected = Issue::Mismatch;
        problem = 22;
    }
    SUBCASE("RAM modified before DMA") {
        ++ta[3][1];
        expected = Issue::Mismatch;
        problem = 25;
    }
    SUBCASE("middle burst invalidated") {
        replace = true;
        expected = Issue::NoOrigin;
        problem = 16;
    }
    r.request(0, 4);
    r.emit(Trace::NativeStrip, {pos, queue}, std::as_bytes(std::span{sq}));
    r.emit(Trace::Outcome, {1});
    r.emit(Trace::Dma, {0, ram_base + pos, 1});
    if (replace)
        r.emit(Trace::Invalidate, {pos + 64});
    r.emit(Trace::Dma, {8, ram_base + pos + 32, 3});
    const auto out = r.render(ta);
    CHECK(out->issue == expected);
    CHECK(out->problem_word == problem);
    CHECK(out->covered == (expected == Issue::None));
}

TEST_CASE("Ninja native SetData can share a Begin with ordinary vertices") {
    Run r;
    r.emit(Trace::Request, {17, 4, 8, 0, 9});
    r.emit(Trace::Destination, {queue, 1});
    r.send(0, std::span{triangle}.first(1));
    r.emit(Trace::Outcome, {1});
    r.request(0, 3);
    r.emit(Trace::NativeStrip, {64, queue}, std::as_bytes(std::span{triangle}.subspan(1)));
    r.emit(Trace::Outcome, {1});
    r.emit(Trace::Dma, {8, ram_base + 64, 3});
    r.draw(32, true, std::span{triangle}.subspan(1));
    const std::array ta{header, a, b, c, a, b, c};
    const auto out = r.render(ta);
    REQUIRE(out->issue == Issue::None);
    REQUIRE(out->strips.size() == 2);
    CHECK(out->strips[0].material[3] == header[3]);
    CHECK(out->strips[1].header == 0);
    CHECK(out->strips[1].first == 3);
}

TEST_CASE("Ninja segmented draws retain one Begin across steps and VBlanks") {
    Run r;
    r.emit(Trace::Request, {17, 4, 8, 0, 9});
    r.emit(Trace::Destination, {queue, 1});
    r.send(0, std::span{triangle}.first(1));
    r.emit(Trace::Outcome, {1});
    r.draw(8, true, std::span{triangle}.subspan(1));
    r.emit(Trace::VBlank, {11});
    r.emit(Trace::Step, {12, 1});
    r.draw(32, true, std::span{triangle}.subspan(1));
    r.emit(Trace::Request, {18, 6, 8});
    r.emit(Trace::Outcome, {1});
    const std::array ta{header, a, b, c, a, b, c};
    const auto out = r.render(ta);
    REQUIRE(out->issue == Issue::None);
    REQUIRE(out->strips.size() == 2);
    CHECK(out->strips[1].header == 0);
    CHECK(out->strips[1].first == 3);
    CHECK(out->strips[1].count == 3);
    CHECK(out->strips[1].material[3] == header[3]);
}

TEST_CASE("Ninja projects before or after the header but before vertices") {
    Run r;
    auto object = input;
    ++object[0].x;
    r.request(3, 4, object);
    r.emit(Trace::Outcome, {5});
    auto predicted = input;
    Issue issue = Issue::None;
    bool project = true;
    SUBCASE("projection changes only XYZ") {}
    SUBCASE("projection is missing") {
        project = false;
        issue = Issue::Incomplete;
    }
    SUBCASE("projection changes a packed color") {
        ++predicted[1].color;
        issue = Issue::Mismatch;
    }
    r.send(0, std::span{triangle}.first(1));
    if (project)
        r.emit(Trace::Projected, {queue, 3, 0}, std::as_bytes(std::span{predicted}));
    r.send(8, std::span{triangle}.subspan(1), true, 1);
    auto out = r.render();
    REQUIRE(out->issue == issue);
    if (issue == Issue::None) {
        REQUIRE(out->vertices.size() == 3);
        CHECK(out->vertices[0].x == input[0].x);
    }
}

TEST_CASE("Ninja clip output can split at intersections and fails as a unit") {
    Run r;
    const std::array source{input[0], input[1], input[2], input[1]};
    r.request(3, 5, source);
    r.emit(Trace::Projected, {queue, 4, 1}, std::as_bytes(std::span{source}));
    r.send(0, std::span{triangle}.first(1));
    std::array prediction{a, b, c, a, b, c};
    prediction[3][1] = 77;
    auto sq = prediction;
    std::array ta{header, a, b, c, prediction[3], b, c};
    Issue issue = Issue::None;
    SUBCASE("both strips use projected output") {}
    SUBCASE("second strip differs at TA") {
        ++ta[6][6];
        issue = Issue::Mismatch;
    }
    SUBCASE("second strip differs at SQ") {
        ++sq[5][1];
        issue = Issue::Mismatch;
    }
    SUBCASE("missing final marker") {
        prediction[5][0] = a[0];
        issue = Issue::Incomplete;
    }
    SUBCASE("clip violates canonical attributes") {
        ++prediction[4][7];
        issue = Issue::Mismatch;
    }
    r.emit(Trace::Clipped, {queue, 6}, std::as_bytes(std::span{prediction}));
    r.send(8, sq, true, 1);
    r.emit(Trace::Outcome, {1});
    const auto out = r.render(ta);
    REQUIRE(out->issue == issue);
    if (issue == Issue::None) {
        REQUIRE(out->strips.size() == 2);
        CHECK(out->covered);
        CHECK(out->strips[0].count == 3);
        CHECK(out->strips[1].first == 3);
        CHECK(out->strips[1].header == 0);
        REQUIRE(out->vertices.size() == 6);
        CHECK(out->vertices[3].x == 77);
    } else {
        CHECK(out->strips.empty());
        CHECK(out->vertices.empty());
        CHECK_FALSE(out->covered);
    }
}

TEST_CASE("Ninja rejects have no output, empty clip headers require a boundary") {
    Run r;
    r.request(3, 4);
    r.emit(Trace::Outcome, {2});
    r.emit(Trace::Projected, {queue, 3, 2});
    r.request(3, 4);
    r.emit(Trace::Outcome, {5});
    r.emit(Trace::Projected, {queue, 3, 1}, std::as_bytes(std::span{input}));
    r.send(0, std::span{triangle}.first(1));
    SUBCASE("clip followed by another draw") {
        r.emit(Trace::Clipped, {queue, 0});
        r.draw(8);
        const auto out = r.render(std::array{header, header, a, b, c});
        REQUIRE(out->issue == Issue::None);
        CHECK(out->empty_headers == 1);
        CHECK(out->covered);
        REQUIRE(out->strips.size() == 1);
        CHECK(out->strips[0].header == 8);
    }
    SUBCASE("truncated") {
        r.emit(Trace::Clipped, {queue, 0});
        CHECK(r.render(std::span{triangle}.first(1))->issue == Issue::Incomplete);
    }
    SUBCASE("pending clip cursor followed by its terminator") {
        const Burst end{0, 1, 2, 3, 4, 5, 6, 7};
        r.send(8, std::span{&end, 1}, true, 1);
        auto ta = std::array{header, end};
        SUBCASE("all eight words match") {
            const auto out = r.render(ta);
            CHECK(out->issue == Issue::Empty);
            CHECK(out->empty_headers == 1);
        }
        SUBCASE("the last word changed") {
            ++ta[1][7];
            CHECK(r.render(ta)->issue == Issue::Mismatch);
        }
    }
}

TEST_CASE("Ninja rejects unsupported packets without keeping a usable prefix") {
    for (const Word pcw : {0xa0000000u, 0x81000000u, 0x83000000u, 0x85000000u, 0x80000009u,
                           0x80000040u, 0x80000010u, 0x80020000u, 0x20000000u, 0x60000000u}) {
        Run r;
        r.draw();
        const auto ta = std::array{header, a, b, c, Burst{pcw}};
        const auto out = r.render(ta);
        CHECK(out->issue == Issue::Unsupported);
        CHECK(out->problem_word == 32);
        CHECK(out->strips.empty());
        CHECK(out->vertices.empty());
        CHECK_FALSE(out->covered);
    }
}

TEST_CASE("Ninja full coverage requires direct proof of all active packets") {
    Run r;
    r.draw(8);
    auto out = r.render(std::array{header, header, a, b, c});
    REQUIRE(out->issue == Issue::None);
    CHECK_FALSE(out->covered);
    REQUIRE(out->strips.size() == 1);
    CHECK(out->strips[0].header == 8);
    r.draw();
    CHECK(r.render(std::array{header, a, b, c, Burst{}})->covered);
    r.draw();
    r.emit(Trace::Render, {11, 0, 0, 0, Trace::Active}, std::as_bytes(std::span{triangle}));
    CHECK(r.render()->issue == Issue::NoOrigin);  // the untaken batch cannot leak
}

TEST_CASE("Ninja recognizes inert list setup with explicit packet boundaries") {
    Run r;
    const std::array ta{Burst{0x808c0002, 1, 2, 3},
                        Burst{},
                        Burst{0x818c0002},
                        Burst{},
                        Burst{0x838c0002},
                        Burst{},
                        Burst{0x848c0002},
                        Burst{},
                        Burst{0x828c0002},
                        header,
                        a,
                        b,
                        c};
    r.draw(72);
    const auto out = r.render(ta);
    REQUIRE(out->issue == Issue::None);
    CHECK(out->covered);
    REQUIRE(out->strips.size() == 1);
    CHECK(out->strips[0].header == 72);
    CHECK(out->empty_headers == 0);  // setup packets are not clipped draws
    render::DisplayList decoder;
    for (const auto& p : ta) decoder.feed(p.data());
    const auto& frame = decoder.frame();
    CHECK(frame.modifiers.empty());
    CHECK(frame.strips == 1);
    CHECK(frame.vertices.size() == 3);
    CHECK(frame.unknown_parameters == 0);
    REQUIRE(frame.lists[2].size() == 1);
    CHECK(frame.lists[2][0].pcw == header[0]);
    CHECK(frame.lists[2][0].first == 0);
}

TEST_CASE("Ninja rejects actual modifiers and missing or unproven setup boundaries") {
    Run r;
    r.draw();
    const Burst modifier{0x818c0002};
    SUBCASE("actual modifier with a second half resembling an EOL") {
        const std::array ta{header, a, b, c, modifier, a, Burst{}};
        render::DisplayList decoder;
        for (const auto& p : ta) decoder.feed(p.data());
        CHECK(decoder.frame().modifiers.size() == 1);
        CHECK(r.render(ta)->issue == Issue::Unsupported);
    }
    SUBCASE("truncated modifier header") {
        CHECK(r.render(std::array{header, a, b, c, modifier})->issue == Issue::Unsupported);
    }
    SUBCASE("unowned ordinary header with vertices") {
        const std::array ta{header, a, b, c, Burst{0x808c0002}, a, b, c};
        CHECK(r.render(ta)->issue == Issue::NoOrigin);
    }
}

TEST_CASE("Ninja retains saved draws after an oversized draw with missing vertices") {
    Run r;
    r.draw();
    r.emit(Trace::List, {64, Trace::Init, 32});
    r.emit(Trace::Request, {7, 5, 8, 0, 4097, 0, 0});
    r.emit(Trace::Destination, {queue, 4098});
    r.emit(Trace::Outcome, {1});
    r.send(0, triangle);
    CHECK(r.render(triangle, 64)->issue == Issue::Capacity);
    CHECK(r.render(triangle, 0, Trace::Saved)->covered);
}

TEST_CASE("Ninja falls back independently for each missing or invalid submission") {
    Run r;
    SUBCASE("wrong cursor even with identical data") {
        r.request(0, 4);
        r.send(0, triangle, true, 17);
        r.emit(Trace::Outcome, {1});
        CHECK(r.render()->issue == Issue::NoOrigin);
    }
    SUBCASE("recording gap") {
        r.draw();
        r.emit(Trace::Gap, {71, 5, 9});
        CHECK(r.render()->issue == Issue::NoOrigin);
    }
    SUBCASE("DMA past the packet budget") {
        r.emit(Trace::Dma, {0, ram_base, 131073});
        CHECK(r.render()->issue == Issue::Capacity);
    }
    SUBCASE("short gaps cannot identify a missing registration or a budget overrun") {
        r.draw();
        r.emit(Trace::Gap, {Trace::Clipped});
        CHECK(r.render()->issue == Issue::Gap);
    }
    SUBCASE("excessive draw count") {
        r.emit(Trace::Request, {7, 5, 8, 0, 4097, 0, 0});
        r.emit(Trace::Destination, {queue, 4098});
        r.emit(Trace::Outcome, {1});
        r.send(0, triangle);
        CHECK(r.render()->issue == Issue::Capacity);
    }
    SUBCASE("stale legacy list") {
        r.draw();
        CHECK(r.render(triangle, 0, Trace::Legacy)->issue == Issue::Unsupported);
        r.emit(Trace::List, {0, Trace::LegacyInit, 32});
    }
    SUBCASE("fallback consumed active storage") {
        r.draw();
        CHECK(r.render(triangle, 0, Trace::Fallback)->issue == Issue::Unsupported);
    }
    r.draw();
    const auto out = r.render();
    CHECK(out->serial == 2);
    CHECK(out->issue == Issue::None);
}
}  // namespace
