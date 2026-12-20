#include "netplay/playback_gap.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

#include "doctest.h"

namespace dream::netplay {
namespace {
using Stereo = std::array<std::int16_t, 2>;

struct Loop {
    PlaybackGap::Registers regs{};
    std::vector<std::uint8_t> wave = std::vector<std::uint8_t>(mem::DcMemory::kAramSize);
    aica::Mixer mixer{regs.data(), wave.data()};

    Loop() {
        // A period not divisible by the 256-sample refill or by the overlap.
        for (int i = 0; i < 251; ++i) {
            const auto v = static_cast<std::int16_t>((i - 125) * 80);
            std::memcpy(wave.data() + 0x1000 + i * 2, &v, sizeof(v));
        }
        const auto set = [&](unsigned offset, std::uint16_t value) {
            std::memcpy(regs.data() + offset, &value, sizeof(value));
            if (offset < 0x80)
                mixer.channel_reg_written(0, offset, 2);
        };
        set(0x04, 0x1000);
        set(0x00, 0x200);
        set(0x0c, 251);
        set(0x10, 31);
        set(0x14, 31);
        set(0x24, 15u << 8);
        set(0x28, 1u << 5);
        set(0x2800, 15);
        set(0x00, 0xc200);
    }

    Stereo sample() {
        Stereo out{};
        mixer.sample(out[0], out[1]);
        return out;
    }
};

TEST_CASE("playback: repeated waits preserve the confirmed AICA position and DSP memory") {
    Loop control, local;
    PlaybackGap gap(local.mixer, local.regs, local.wave.data());
    auto* previous = mem::WriteWatch::active;
    for (unsigned i = 0; i < 512; ++i) REQUIRE(local.sample() == control.sample());
    for (unsigned chunks : {1u, 4u, 100u, 2u}) {
        constexpr unsigned offset = 0x80ff;
        bool audible = false;
        for (unsigned chunk = 0; chunk < chunks; ++chunk) {
            gap.extend([&] {
                // Model DSP stores crossing a tracking block, then overwriting it.
                mem::WriteWatch::before(mem::Bank::Aram, local.wave.data(), offset, 2);
                ++local.wave[offset];
                ++local.wave[offset + 1];
                ++local.regs[0x3001];
                for (unsigned i = 0; i < 256; ++i) audible |= local.sample()[0] != 0;
            });
            REQUIRE(mem::WriteWatch::active == previous);
        }
        CHECK(audible);
        // Peek at the next sample without consuming it before resume().
        Checkpoint peek;
        local.mixer.capture(peek);
        const auto outgoing = local.sample();
        peek.restore();
        gap.resume();
        gap.resume();
        CHECK(mem::WriteWatch::active == previous);
        CHECK(local.wave[offset] == 0);
        CHECK(local.wave[offset + 1] == 0);
        CHECK(local.regs[0x3001] == 0);
        for (unsigned i = 0; i < 735; ++i) {
            const auto expected = control.sample();
            auto value = local.sample();
            REQUIRE(value == expected);
            gap.blend(value[0], value[1]);
            if (i == 0)
                CHECK(value == outgoing);
            if (i >= PlaybackGap::overlap)
                REQUIRE(value == expected);
        }
    }
}
}  // namespace
}  // namespace dream::netplay
