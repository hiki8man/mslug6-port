#include <cstdint>
#include <initializer_list>

#include "dream/translator/emit.h"
#include "dream/translator/sh4/timing.h"

#include "doctest.h"

namespace {
using namespace dream::sh4;

unsigned elapsed(std::initializer_list<std::uint16_t> words, bool taken = false, bool pr = false,
                 bool sz = false) {
    timing::Pipeline pipe;
    unsigned total = 0;
    for (const auto word : words) {
        const auto i = decode(word);
        REQUIRE(i.valid());
        total += pipe.issue(i, pr, sz);
    }
    return total + (taken ? pipe.taken_penalty() : 0);
}

TEST_CASE("SH-4 issue pairs, zero latency moves and integer load interlocks") {
    CHECK(elapsed({0x7101, 0x7201}) == 2);  // two EX
    CHECK(elapsed({0x7101, 0x6322}) == 1);  // independent EX + LS
    CHECK(elapsed({9, 9, 9}) == 2);         // no triple issue
    CHECK(elapsed({0x6103, 0x312C}) == 1);  // mov r0,r1; add r2,r1
    CHECK(elapsed({0x6212, 0x332C}) == 3);  // mov.l @r1,r2; add r2,r3
    CHECK(elapsed({0x6212, 0x432C}) == 4);  // SHAD with loaded count
    CHECK(elapsed({0x6212, 0x432D}) == 4);  // SHLD with loaded count
    CHECK(elapsed({0x6212, 0x423C}) == 3);  // shift data, not count
}

TEST_CASE("SH-4 branch transfer, T dependency and delay slot issue") {
    CHECK(elapsed({0x7101, 0xA002, 9}) == 2);  // ADD + BRA, then slot
    CHECK(elapsed({0x2018, 0x8902}) == 2);     // TST sets T
    CHECK(elapsed({0x2018, 0x8902}, true) == 3);
    CHECK(elapsed({0x8D02, 9}) == 1);
    CHECK(elapsed({0x8D02, 9}, true) == 2);
    CHECK(elapsed({0x8D00, 9}, true) == 1);
}

TEST_CASE("SH-4 floating-point forwarding, resource locks and write ordering") {
    CHECK(elapsed({0xF03D, 0x015A}) == 2);  // FTRC then STS FPUL
    CHECK(elapsed({0xF020, 0xF040}) == 4);
    CHECK(elapsed({0xF020, 0xF040}, false, true) == 9);
    CHECK(elapsed({0xF46D, 0xF40C}) == 11);  // FSQRT and FMOV to same FR
    CHECK(elapsed({0xF1FD, 0xF5FD, 0xF9FD, 0xFDFD}) == 13);
    CHECK(elapsed({0xF1FD, 0xF118}, false, false, true) == 6);  // write XD0 after FTRV
    CHECK(elapsed({0xF128, 0xF1FD}) == 4);  // load FR1, FTRV needs wide LS forwarding
    CHECK(elapsed({0xF128, 0xF1FD}, false, false, true) == 4);  // XD0 also read by FTRV
    CHECK(elapsed({0xF128, 0xF0ED}, false, false, true) == 1);  // FIPR only needs FV0
}

TEST_CASE("SH-4 resetting the pipeline discards every reservation") {
    timing::Pipeline pipe;
    for (unsigned raw = 0; raw < 65536; ++raw) {
        const auto i = decode(static_cast<std::uint16_t>(raw));
        if (!i.valid() || i.sh4a_only)
            continue;
        pipe.issue(decode(0xF46D));
        pipe.issue(decode(0xF1FD));
        pipe.issue(decode(0x8D02));
        pipe.reset();
        timing::Pipeline fresh;
        const auto n = pipe.issue(i);
        CHECK(n == fresh.issue(i));
        CHECK(pipe.taken_penalty() == fresh.taken_penalty());
        CHECK((n > 0 && n <= 16));
    }
}

TEST_CASE("a mode write carries its remaining delay into the new window") {
    timing::Pipeline pipe;
    const auto lds = decode(0x406A);
    const auto add = decode(0xF020);
    CHECK(pipe.issue(lds) == 1);
    pipe.restart_after(lds);
    CHECK(pipe.issue(add) == 4);
    pipe.restart_after(lds);
    CHECK(pipe.issue(decode(0x7101)) == 1);
    CHECK(pipe.issue(add) == 3);
}

TEST_CASE("AOT resolves PR when known and selects a precomputed time otherwise") {
    using namespace dream::translator;
    Image image{{}, 0x8C010000u};
    for (unsigned word : {0xF020, 0xF040, 11, 9}) {
        image.bytes.push_back(static_cast<std::uint8_t>(word));
        image.bytes.push_back(static_cast<std::uint8_t>(word >> 8));
    }
    const auto code = emit_unit(image, {{image.base, image.base + 8, "timed", 0xffffffffu}}, {});
    CHECK(code.source.find("c.cycles += ((c.fpscr & FPSCR_PR) ? 12 : 7);") != std::string::npos);
    CHECK(code.source.find("Pipeline") == std::string::npos);
}

TEST_CASE("AOT applies a call slot before propagating SZ and the callee's exit mode") {
    using namespace dream::translator;
    Image image{{}, 0x8C010000u};
    // Call in SZ=1 via FSCHG in the slot. The callee loads a pair, consumes FR1,
    // and resets FPSCR. Back in the caller the next load must be 4 bytes.
    for (unsigned word : {0xE100, 0x416A, 0xB004, 0xF3FD, 0xF039, 11, 9, 9, 0xF029, 0xF210, 0xE100,
                          0x416A, 11, 9}) {
        image.bytes.push_back(static_cast<std::uint8_t>(word));
        image.bytes.push_back(static_cast<std::uint8_t>(word >> 8));
    }
    const auto code = emit_unit(
        image,
        {{image.base, image.base + 16, "caller"}, {image.base + 16, image.base + 28, "callee"}},
        {});
    REQUIRE(code.unlowered == 0);
    CHECK(code.fp_runtime_branches == 0);
    CHECK(code.source.find("c.r[2] += 8;") != std::string::npos);
    CHECK(code.source.find("c.r[3] += 4;") != std::string::npos);
}
}  // namespace
