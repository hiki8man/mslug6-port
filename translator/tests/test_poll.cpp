#include "dream/translator/emit.h"

#include "doctest.h"

namespace {
using namespace dream::translator;

bool recognised(std::uint16_t load, std::uint16_t test, std::uint16_t branch, std::uint16_t slot,
                bool checks = true) {
    Image image{{}, 0x8C010000u};
    for (const std::uint16_t word :
         {load, test, branch, slot, std::uint16_t{11}, std::uint16_t{9}}) {
        image.bytes.push_back(static_cast<std::uint8_t>(word));
        image.bytes.push_back(static_cast<std::uint8_t>(word >> 8));
    }
    EmitOptions options;
    options.irq_checks = checks;
    const auto code = emit_unit(image, {{image.base, image.base + 12, "poll"}}, options);
    return code.source.find("skip_ram_poll(") != std::string::npos;
}

TEST_CASE("only idempotent load/test loops qualify for a RAM poll") {
    // mov.l @r1,r0 / tst r0,r0 / bt or bt/s to the load / nop
    CHECK(recognised(0x6012, 0x2008, 0x89FC, 9));
    CHECK(recognised(0x6012, 0x2008, 0x8DFC, 9));
    CHECK_FALSE(recognised(0x6012, 0x2008, 0x89FC, 9, false));
    CHECK_FALSE(recognised(0x6002, 0x2008, 0x89FC, 9));       // pointer changed
    CHECK_FALSE(recognised(0x6016, 0x2008, 0x89FC, 9));       // post-increment
    CHECK_FALSE(recognised(0x6012, 0x7001, 0x89FC, 9));       // add
    CHECK_FALSE(recognised(0x2012, 0x2008, 0x89FC, 9));       // store
    CHECK_FALSE(recognised(0x6012, 0x2008, 0x8DFC, 0x7101));  // nonempty delay slot
}
TEST_CASE("multi-block polls guard branch outcomes and exclude the store path") {
    Image image{{}, 0x8C010000u};
    // mov.l @r1,r0 / tst r0,r0 / bt back / mov.l r1,@r0 / back: bra head / nop
    for (unsigned word : {0x6012, 0x2008, 0x8900, 0x2012, 0xAFFA, 9}) {
        image.bytes.push_back(static_cast<std::uint8_t>(word));
        image.bytes.push_back(static_cast<std::uint8_t>(word >> 8));
    }
    EmitOptions options;
    options.irq_checks = true;
    const auto code = emit_unit(image, {{image.base, image.base + 12, "poll"}}, options);
    CHECK(code.source.find("skip_verified_poll(c, m, 6,") != std::string::npos);
    CHECK(code.source.find("if (!trial.t) { return false; }") != std::string::npos);
    CHECK(code.source.find("ram.write") == std::string::npos);
}

TEST_CASE("folded self-comparisons leave the probe and IRQ check intact") {
    for (unsigned op : {0x3000u, 0x3002u}) {
        Image image{{}, 0x8C010000u};
        for (unsigned word : {0x6012u, op, 0xAFFCu, 9u}) {
            image.bytes.push_back(static_cast<std::uint8_t>(word));
            image.bytes.push_back(static_cast<std::uint8_t>(word >> 8));
        }
        EmitOptions options;
        options.irq_checks = true;
        const auto code = emit_unit(image, {{image.base, image.base + 8, "poll"}}, options);
        const auto begin = code.source.find("skip_verified_poll(");
        REQUIRE(begin != std::string::npos);
        const auto end = code.source.find("deliver_irq(", begin);
        REQUIRE(end != std::string::npos);
        CHECK(code.source.substr(begin, end - begin).find("//") == std::string::npos);
    }
}

TEST_CASE("the resume index only redirects unique interior labels hidden by a later entry") {
    Image image{{}, 0x8C010000u};
    // bt +8 / rts / nop / nop / rts / nop
    for (unsigned word : {0x8902, 11, 9, 9, 11, 9}) {
        image.bytes.push_back(static_cast<std::uint8_t>(word));
        image.bytes.push_back(static_cast<std::uint8_t>(word >> 8));
    }
    const FunctionSpec outer{image.base, image.base + 12, "outer"};
    const FunctionSpec inner{image.base + 2, image.base + 6, "inner"};
    const FunctionSpec exact{image.base + 8, image.base + 12, "exact"};
    const auto index = [](const auto& result) {
        return result.source.find("kResumeRoutes[]") != std::string::npos;
    };
    CHECK_FALSE(index(emit_unit(image, {outer}, {})));
    CHECK(index(emit_unit(image, {outer, inner}, {})));
    CHECK_FALSE(index(emit_unit(image, {inner, outer, exact}, {})));
    EmitOptions overlay;
    overlay.overlay = true;
    CHECK_FALSE(index(emit_unit(image, {outer, inner}, overlay)));
}
}  // namespace
