#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "dream/runtime/devinterp/interpreter.h"
#include "dream/runtime/sh4/ops.h"

#include "doctest.h"
#include "pipeline.h"

TEST_CASE("pipeline: dependent FADD and BF/S slot use the same cycles on both paths") {
    using namespace dream;
    constexpr std::uint32_t start = 0x8c060000u;
    BareMemory m;
    std::ifstream image(std::filesystem::path(u8"" DREAM_PIPELINE_IMAGE), std::ios::binary);
    REQUIRE(image.good());
    std::uint32_t pc = start;
    for (char byte; image.get(byte);) m.write8(pc++, static_cast<std::uint8_t>(byte));
    REQUIRE(pc == start + 20);
    m.write32(0x8c020000u, 3);
    const bool benchmark = std::getenv("DREAM_BENCH_PIPELINE") != nullptr;
    const unsigned n = benchmark ? 200000 : 128;
    for (unsigned pr : {0u, 1u}) {
        // The final branch falls through (-1) and RTS with NOP adds three.
        const auto expected = (pr ? 13u : 8u) * n + 2;
        for (bool interp : {false, true}) {
            CAPTURE(pr);
            CAPTURE(interp);
            double elapsed[7]{};
            for (int i = benchmark ? -1 : 0; i < (benchmark ? 7 : 1); ++i) {
                sh4::Ctx c{};
                c.sr = 0x700000f0;
                c.pc = start;
                c.pr = 0x8c00fff0;
                c.r[1] = 0x8c020000u;
                c.r[4] = n;
                c.next_event = UINT64_MAX;
                sh4::write_fpscr(c, pr ? sh4::FPSCR_PR : 0);
                if (pr) {
                    sh4::set_dr(c, 2, 1);
                    sh4::set_dr(c, 4, 2);
                } else {
                    c.fr[2] = 1;
                    c.fr[4] = 2;
                }
                devinterp::Options options;
                options.max_instructions = 8 * n + 10;
                options.call_translated = false;
                auto stop = devinterp::Stop::Returned;
                const auto begin = std::chrono::steady_clock::now();
                if (interp)
                    stop = devinterp::run(c, m, c.pr, options);
                else
                    gen::pipeline_probe(c, m);
                const auto end = std::chrono::steady_clock::now();
                fenv::reset_host();
                if (i >= 0)
                    elapsed[i] = std::chrono::duration<double, std::milli>(end - begin).count();
                REQUIRE(stop == devinterp::Stop::Returned);
                REQUIRE(c.cycles == expected);
                REQUIRE(c.r[3] == 3 * n);
                REQUIRE(c.r[5] == n);
                REQUIRE(c.r[7] == n);
                REQUIRE((pr ? sh4::get_dr(c, 0) : c.fr[0]) == 3 * n);
            }
            if (benchmark) {
                std::sort(elapsed, elapsed + 7);
                std::printf("bits=%u PR=%u path=%s cycles=%u median_ms=%.5f\n",
                            static_cast<unsigned>(sizeof(void*) * 8), pr, interp ? "interp" : "aot",
                            expected, elapsed[3]);
            }
        }
    }
}
