#include <array>
#include <bit>
#include <sstream>
#include <stdexcept>

#include "doctest.h"
#include "video/ninja_commands.h"
#include "video/render_sequence.h"

namespace {
using namespace dream;
using Word = std::uint32_t;
constexpr Word textured = 0x828C000A;
constexpr Word z = 0x3f800000;

TEST_CASE("Ninja commands keep list order, float bits and only active attributes") {
    render::Frame frame;
    std::array<native::sdk::Vertex, 4> input{};
    input[0] = {0x80000000, 0x7fc10001, z, 0x3f000000, z, 0x12345678, 0xabcd1234};
    input[1].z = 0xc0000000;
    for (const Word pcw : {textured, 0x80000002u, textured | 4u, 0x8400000au})
        REQUIRE(boot::append_ninja_command(frame, {{pcw, 1, 2, 3}, 47, input}));
    input[0] = {};
    CHECK(frame.strips == 4);
    REQUIRE(frame.vertices.size() == 16);
    REQUIRE(frame.lists[2].size() == 2);
    CHECK(frame.lists[2][0].first == 0);
    CHECK(frame.lists[2][1].first == 8);
    CHECK(frame.lists[2][1].sprite_group == 47);
    CHECK(frame.lists[0].at(0).first == 4);
    CHECK(frame.lists[4].at(0).first == 12);
    CHECK(frame.min_z == -2.f);
    CHECK(frame.max_z == 1.f);
    CHECK(std::bit_cast<Word>(frame.vertices[0].x) == 0x80000000);
    CHECK(std::bit_cast<Word>(frame.vertices[0].y) == 0x7fc10001);
    CHECK(frame.vertices[0].u == .5f);
    CHECK(frame.vertices[0].offset == 0);
    CHECK(frame.vertices[4].u == 0.f);
    CHECK(frame.vertices[4].v == 0.f);
    CHECK(frame.vertices[4].base == 0x12345678);
    CHECK(frame.vertices[8].offset == 0xabcd1234);
    for (const Word pcw : {0xa0000000u, 0x81000000u, 0x83000000u, 0x85000000u, textured | 1u,
                           textured | 0x40u, textured | 0x10u, textured | 0x20000u})
        CHECK_FALSE(boot::append_ninja_command(frame, {{pcw, 1, 2, 3}, 47, input}));
    CHECK_FALSE(boot::append_ninja_command(frame, {{textured, 1, 2, 3}, 47, {input.data(), 2}}));
    CHECK(frame.strips == 4);
    CHECK(frame.vertices.size() == 16);
}

TEST_CASE("Ninja replay validates command bytes independently of TA") {
    boot::SequenceDraw draw{};
    draw.frame = 10;
    draw.count = 1;
    draw.words = {textured, 2, 3, 4, 0, 0, 0, 0};
    std::vector<Word> body{10, 32, 1, textured, 2, 3, 4, 0, 0, 0, 0, 17, 3};
    for (Word i = 0; i < 3; ++i) {
        draw.words.insert(draw.words.end(),
                          {i == 2 ? 0xf0000000u : 0xe0000000u, i, z, z, z, 0, 42, 0xabcd});
        body.insert(body.end(), {i, z, z, z, 0, 42, 0});
    }
    render::DisplayList decoder;
    decoder.feed_stream(draw.words.data(), draw.words.size());
    const auto read = [&]() {
        std::string data("AWCM0001");
        data.append(reinterpret_cast<const char*>(body.data()), sizeof(Word) * body.size());
        std::istringstream in(data);
        return boot::verify_ninja_commands(in, draw, decoder.frame());
    };
    const auto valid = read();
    CHECK(valid.lists[2].at(0).sprite_group == 17);
    CHECK(valid.vertices.at(2).base == 42);

    SUBCASE("wrong VBlank") {
        ++body[0];
    }
    SUBCASE("different material") {
        ++body[6];
    }
    SUBCASE("different vertex") {
        ++body[13];
    }
    SUBCASE("truncated") {
        body.pop_back();
    }
    SUBCASE("trailing data") {
        body.push_back(0);
    }
    SUBCASE("excessive vertex count") {
        body[12] = 0xffffffffu;
    }
    SUBCASE("unsupported clip") {
        body[7] = 32;
    }
    SUBCASE("multiple submissions") {
        ++draw.count;
    }
    SUBCASE("RTT") {
        draw.target.texture = true;
    }
    CHECK_THROWS_AS(read(), std::runtime_error);
}

TEST_CASE("Ninja replay can represent a verified header with no strip") {
    boot::SequenceDraw draw{};
    draw.count = 1;
    draw.words.resize(16);
    draw.words[0] = textured;
    render::DisplayList decoder;
    decoder.feed_stream(draw.words.data(), draw.words.size());
    const Word header[] = {0, 16, 0};
    std::string data("AWCM0001");
    data.append(reinterpret_cast<const char*>(header), sizeof header);
    std::istringstream in(data);
    CHECK(boot::verify_ninja_commands(in, draw, decoder.frame()).vertices.empty());
}
}  // namespace
