#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>

#include "dream/runtime/pvr/core.h"
#include "dream/runtime/system.h"

#include "boot/video/render_sequence.h"
#include "doctest.h"

namespace {
namespace fs = std::filesystem;
using namespace dream;
using Core = pvr::Core;
using boot::SequenceDraw;
constexpr auto kSize = mem::DcMemory::kVramSize;

struct SequenceTest {
    System sys;
    Core pvr{sys.sched, sys.holly, sys.spg, sys.memory};
    fs::path file = fs::temp_directory_path() /
                    ("dream-sequence-" +
                     std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    boot::SequenceCapture capture;
    std::vector<std::uint8_t> scratch = std::vector<std::uint8_t>(kSize);

    ~SequenceTest() {
        std::error_code ec;
        fs::remove(file, ec);
    }
    void reg(unsigned offset, unsigned value) { pvr.write(Core::kRegBase + offset, value, 4); }
};

TEST_CASE_FIXTURE(SequenceTest, "sequence: RTT survives a later upload to the same VRAM page") {
    unsigned calls = 0;
    pvr.on_render = [&](const auto&) { ++calls; };
    capture.attach(sys, pvr, file.string(), 37, 37);
    pvr.on_render({});  // before the chosen VBlank
    sys.spg.on_vblank_out();
    reg(Core::kFbWSof1, 0x01000100);
    reg(Core::kFbWCtrl, 1);  // RGB565
    reg(0x68, 1u << 16);
    reg(0x6C, 1u << 16);  // 2x2
    reg(0x4C, 1);         // 8-byte pitch
    sys.ctx.cycles = 11;
    sys.memory.write8(0x04000104, 0x42);
    pvr.on_render(std::vector<std::uint32_t>(8));
    SUBCASE("window capture omits the original GPU's texture") {
        sys.memory.write32(0x04000100, 0xABCD1234);
        capture.after_writeback(sys.memory.vram());
    }
    SUBCASE("headless capture has no GPU writeback") {}
    sys.memory.write8(0x04000102, 0xBB);
    sys.memory.write8(0x04000105, 0xCC);
    sys.ctx.cycles = 29;
    reg(Core::kFbWSof1, 0x2000);
    pvr.on_render({});  // even a background-only draw must be retained
    sys.spg.on_vblank_out();
    pvr.on_render({});
    REQUIRE(capture.finish(false));
    CHECK(calls == 4);
    CHECK(sys.memory.take_vram_pages()[0]);
    const auto live = sys.memory.read32(0x04000100);
    unsigned draws = 0;
    std::ifstream input(file, std::ios::binary);
    boot::read_sequence(input, scratch, [&](const SequenceDraw& draw) {
        CHECK(draw.frame == 37);
        CHECK(draw.count == 2);
        CHECK(draw.index == draws);
        ++draws;
        if (draw.index == 0) {
            CHECK(draw.cycles == 11);
            CHECK(draw.words.size() == 8);
            REQUIRE(draw.target.texture);
            CHECK(draw.target.address == 0x100);
            CHECK(scratch[0x105] == 0);
            const std::array<std::uint32_t, 6> pixels{0xFF, 0xFF00, 0, 0xFF0000, 0xFFFFFF, 0};
            draw.write_texture(scratch, pixels, 3, 2);
        } else {
            CHECK(draw.cycles == 29);
            CHECK(draw.words.empty());
            CHECK_FALSE(draw.target.texture);
            CHECK(draw.target.address == 0x2000);
            CHECK(scratch[0x100] == 0x00);
            CHECK(scratch[0x101] == 0xF8);
            CHECK(scratch[0x102] == 0xBB);
            CHECK(scratch[0x103] == 0x07);
            CHECK(scratch[0x104] == 0x42);
            CHECK(scratch[0x105] == 0xCC);
            CHECK(scratch[0x108] == 0x1F);
            CHECK(scratch[0x10B] == 0xFF);
        }
    });
    CHECK(draws == 2);
    CHECK(sys.memory.read32(0x04000100) == live);
}

TEST_CASE_FIXTURE(SequenceTest, "sequence: reject incomplete and malformed captures") {
    capture.attach(sys, pvr, file.string(), 0, 0);
    sys.spg.on_vblank_out();
    pvr.on_render({});
    pvr.on_render({});
    REQUIRE(capture.finish(false));
    std::ifstream input(file, std::ios::binary);
    std::string data(static_cast<std::size_t>(fs::file_size(file)), '\0');
    REQUIRE(input.read(data.data(), static_cast<std::streamsize>(data.size())).good());
    const auto check = [&] {
        std::istringstream bad(data);
        boot::read_sequence(bad, scratch, [](const SequenceDraw&) {});
    };
    SUBCASE("bad magic") {
        data.front() = '?';
    }
    SUBCASE("unfinished") {
        data[16] = 0;
    }
    SUBCASE("misaligned TA length") {
        data[28] = 1;
    }
    SUBCASE("reserved format") {
        data[32 + Core::kFbWCtrl] = 7;
    }
    SUBCASE("outside VRAM") {
        data[32 + Core::kFbWSof1 + 2] = static_cast<char>(0x80);
    }
    SUBCASE("invalid page") {
        data.back() = 1;
    }
    SUBCASE("truncated") {
        data.pop_back();
    }
    SUBCASE("trailing data") {
        data.push_back('!');
    }
    CHECK_THROWS_AS(check(), std::runtime_error);
}

TEST_CASE_FIXTURE(SequenceTest, "sequence: capture reports missing draws and I/O errors") {
    SUBCASE("missing VBlank") {
        capture.attach(sys, pvr, file.string(), 17, 0);
        CHECK(capture.finish(true));
        CHECK_FALSE(capture.finish(false));
    }
    SUBCASE("missing directory") {
        capture.attach(sys, pvr, (file / "missing").string(), 0, 0);
        sys.spg.on_vblank_out();
        CHECK_THROWS_AS(pvr.on_render({}), std::runtime_error);
        CHECK_FALSE(capture.finish(false));
    }
}
}  // namespace
