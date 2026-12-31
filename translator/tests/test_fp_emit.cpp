#include <cstdint>
#include <initializer_list>
#include <string>

#include "dream/translator/emit.h"

#include "doctest.h"

namespace {
using namespace dream::translator;

EmitResult translate_fp(std::initializer_list<std::uint16_t> words) {
    Image image{{}, 0x8C010000u};
    for (auto word : words) {
        image.bytes.push_back(static_cast<std::uint8_t>(word));
        image.bytes.push_back(static_cast<std::uint8_t>(word >> 8));
    }
    const auto end = image.base + static_cast<std::uint32_t>(image.bytes.size());
    return emit_unit(image, {{image.base, end, "math_probe"}}, {});
}

TEST_CASE("dynamic FPSCR selects both register widths through the shared SH-4 math layer") {
    // lds r1,fpscr leaves PR unknown. Use FR4/FR2 so both double registers are valid.
    const auto code = translate_fp({0x416A, 0xF420, 0xF421, 0xF422, 0xF423, 0xF424, 0xF425, 0xF42D,
                                    0xF43D, 0xF46D, 0x000B, 0x0009});
    REQUIRE(code.unlowered == 0);
    CHECK(code.fp_runtime_branches == 9);
    CHECK(code.source.find("dream/runtime/sh4/math.h") != std::string::npos);
    for (const std::string op : {"add", "sub", "mul", "div", "eq", "gt"}) {
        CAPTURE(op);
        CHECK(code.source.find("fp::" + op + "(c.fr[4], c.fr[2])") != std::string::npos);
        CHECK(code.source.find("fp::" + op + "(get_dr(c, 4), get_dr(c, 2))") != std::string::npos);
    }
    for (const auto* call :
         {"fp::from_i32<float>(c.fpul)", "fp::from_i32<double>(c.fpul)", "fp::ftrc(c.fr[4])",
          "fp::ftrc(get_dr(c, 4))", "fp::sqrt(c.fr[4])", "fp::sqrt(get_dr(c, 4))"}) {
        CAPTURE(call);
        CHECK(code.source.find(call) != std::string::npos);
    }
}

TEST_CASE("specialised SH-4 math calls preserve operands and fixed precision") {
    // Set FPSCR to zero before fabs, fneg, fmac, fsrra, fsca, fipr, ftrv, fsqrt.
    const auto single = translate_fp({0xE100, 0x416A, 0xF45D, 0xF44D, 0xF42E, 0xF47D, 0xF4FD,
                                      0xF9ED, 0xFDFD, 0xF46D, 0x000B, 0x0009});
    REQUIRE(single.unlowered == 0);
    CHECK(single.fp_runtime_branches == 0);
    for (const auto* call :
         {"fp::abs(c.fr[4])", "fp::neg(c.fr[4])", "fp::fmac(c.fr[0], c.fr[2], c.fr[4])",
          "fp::rsqrt(c.fr[4])", "fp::fsca(c, 4)", "fp::fipr(c, 4, 8)", "fp::ftrv(c, 12)",
          "fp::sqrt(c.fr[4])"}) {
        CAPTURE(call);
        CHECK(single.source.find(call) != std::string::npos);
    }

    // Load FPSCR.PR from the 0x00080000 literal before fcnvsd / fsqrt dr4 / fcnvds.
    const auto dbl = translate_fp(
        {0xD103, 0x416A, 0xF4AD, 0xF46D, 0xF4BD, 0x000B, 0x0009, 0x0009, 0x0000, 0x0008});
    REQUIRE(dbl.unlowered == 0);
    CHECK(dbl.fp_runtime_branches == 0);
    CHECK(dbl.source.find("fp::widen(u2f(c.fpul))") != std::string::npos);
    CHECK(dbl.source.find("fp::sqrt(get_dr(c, 4))") != std::string::npos);
    CHECK(dbl.source.find("f2u(fp::narrow(get_dr(c, 4)))") != std::string::npos);
}
}  // namespace
