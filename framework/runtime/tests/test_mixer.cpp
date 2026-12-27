// AICA sound generation (WP2.5 second half): a looping 16-bit PCM channel keyed on through the
// registers produces output that follows the envelope, a noise channel produces output, the DSP
// idles on an empty programme, and the mix is deterministic.
#include <array>
#include <cstdint>
#include <cstdlib>

#include "dream/runtime/aica/aica.h"
#include "dream/runtime/checkpoint.h"
#include "dream/runtime/system.h"

#include "doctest.h"

namespace {

using A = dream::aica::Aica;

struct Rig {
    dream::System sys;
    A aica{sys.sched, sys.holly, sys.memory};
    void w(std::uint32_t off, std::uint32_t v, unsigned size = 2) {
        aica.write(A::kRegBase + off, v, size);
    }
    void square_wave(std::uint32_t at, unsigned period, std::int16_t amp) {
        std::uint8_t* ram = sys.memory.aram() + at;
        for (unsigned i = 0; i < period; ++i) {
            const std::int16_t v = i < period / 2 ? amp : static_cast<std::int16_t>(-amp);
            ram[2 * i] = static_cast<std::uint8_t>(v);
            ram[2 * i + 1] = static_cast<std::uint8_t>(v >> 8);
        }
    }
    // Channel 0: 16-bit PCM at `sa`, loop [0, len), pitch 1:1, fast attack, no decay, fast
    // release, full send level, centre pan, TL 0, filter bypassed (all-zero FLV registers would
    // close it). `ctrl` is the first register word without the key bits; drivers write KYONEX,
    // KYONB, LPCTL, PCMS and SA_hi together, as key_on()/key_off() do.
    std::uint32_t ctrl = 0;
    void program_channel(std::uint32_t sa, unsigned len, bool noise = false) {
        ctrl = ((sa >> 16) & 0x7Fu) | (1u << 9) | (noise ? (1u << 10) : 0u);  // LPCTL, SSCTL
        w(0x04, sa & 0xFFFFu);
        w(0x00, ctrl);
        w(0x08, 0);
        w(0x0C, len);
        w(0x10, 31);        // AR 31, D1R 0, D2R 0
        w(0x14, 31);        // RR 31, DL 0, KRS 0
        w(0x18, 0);         // FNS 0, OCT 0
        w(0x24, 15u << 8);  // DISDL 15, DIPAN 0
        w(0x28, 1u << 5);   // TL 0, LPOFF
        w(0x2800, 15);      // MVOL 15
    }
    void key_on() { w(0x00, ctrl | (1u << 14) | (1u << 15)); }  // KYONB | KYONEX
    void key_off() { w(0x00, ctrl | (1u << 15)); }              // KYONEX, KYONB clear
};

}  // namespace

TEST_CASE("aica: internal DMA moves DSP slots and signals both interrupt controllers") {
    Rig r;
    auto& m = r.sys.memory;
    constexpr unsigned wave = 0x00800000u + 0x65FFFCu;
    m.write32(wave, 0x123456AB);
    m.write32(wave + 4, 0xCAFEBEEF);
    m.write32(wave + 8, 0x12345678);
    r.w(A::kScilv1, A::kIntDmaEnd);
    r.w(A::kScieb, A::kIntDmaEnd);
    r.w(A::kMcieb, A::kIntDmaEnd);
    r.w(A::kScipd, A::kIntScpu);
    r.w(A::kMcipd, A::kIntScpu);
    r.w(A::kDmeaHi, (0x65u << 9) | 0x1FFu);
    r.w(A::kDmeaLo, 0xFFFF);
    r.w(A::kDrga, 0x43FB);  // TEMP[127], low two address bits ignored
    r.w(A::kDlg + 1, 1, 1);
    r.w(A::kDlg, 8);
    CHECK(r.aica.internal_dma_requests == 0);
    CHECK(r.aica.reg16(A::kScipd) == A::kIntScpu);
    CHECK_FALSE(r.sys.holly.raised(dream::holly::Irq::AicaIrq));

    r.aica.arm_reg_write(A::kDlg, 9, 1);
    CHECK(r.aica.internal_dma_requests == 1);
    CHECK(r.aica.reg16(A::kDlg) == 8);
    CHECK(r.aica.arm_reg_read(0x43F8, 4) == 0xAB);
    CHECK(r.aica.arm_reg_read(0x43FC, 4) == 0xBEEF);
    CHECK(r.aica.reg16(A::kScipd) == (A::kIntScpu | A::kIntDmaEnd));
    CHECK(r.aica.reg16(A::kMcipd) == (A::kIntScpu | A::kIntDmaEnd));
    CHECK(r.aica.arm_reg_read(A::kIntReqL, 4) == 2);
    CHECK(r.sys.holly.raised(dream::holly::Irq::AicaIrq));
    CHECK_FALSE(r.sys.holly.raised(dream::holly::Irq::AicaDma));
    r.w(A::kMcire, A::kIntDmaEnd);
    CHECK_FALSE(r.sys.holly.raised(dream::holly::Irq::AicaIrq));

    r.w(A::kDlg + 1, 0x80, 1);  // DDIR, then DEXE
    r.w(A::kDlg, 9, 1);
    CHECK(r.aica.reg16(A::kDlg) == 0x8008);
    CHECK(m.read32(wave) == 0xAB);
    CHECK(m.read32(wave + 4) == 0xBEEF);
    CHECK(m.read32(wave + 8) == 0x12345678);
    r.w(A::kDrga, 0xC3F8);  // DGATE, clear only the destination
    r.w(A::kDlg, 0x8009, 4);
    CHECK(m.read32(wave) == 0);
    CHECK(m.read32(wave + 4) == 0);
    CHECK(m.read32(wave + 8) == 0x12345678);
    CHECK(r.aica.arm_reg_read(0x43FC, 4) == 0xBEEF);
}

TEST_CASE("aica: internal DMA stops at the wave boundary and register clears wrap") {
    Rig r;
    auto& m = r.sys.memory;
    constexpr unsigned last = 0x00800000u + dream::mem::DcMemory::kAramSize - 4;
    m.write32(last, 0xABCD);
    m.write32(0x00800000, 0x11223344);
    r.w(0, 0x0123);
    r.w(A::kDmeaHi, 0xFE00);
    r.w(A::kDmeaLo, 0xFFFC);
    r.w(A::kDrga, 0x7FFC);
    r.w(A::kDlg, 9);
    CHECK(r.aica.reg16(0x7FFC) == 0xABCD);
    CHECK(r.aica.reg16(0) == 0x0123);
    r.w(A::kDrga, 0xFFFC);
    r.w(A::kDlg, 0x8009);
    CHECK(m.read32(last) == 0);
    CHECK(m.read32(0x00800000) == 0x11223344);
    CHECK(m.faults().total() == 0);
    r.w(A::kDlg, 9);  // DGATE to registers does not access wave RAM
    CHECK(r.aica.reg16(0x7FFC) == 0);
    CHECK(r.aica.reg16(0) == 0);
}

TEST_CASE("aica: internal DMA skips its own controls and applies timer side effects") {
    Rig r;
    for (unsigned i = 0; i < 4; ++i) r.sys.memory.write32(0x00801000 + i * 4, 0xFFFF);
    r.sys.memory.write32(0x00801010, 0x02FF);
    r.w(A::kDmeaLo, 0x1000);
    r.w(A::kDrga, A::kDmeaHi);
    r.w(A::kDlg, 21);
    CHECK(r.aica.internal_dma_requests == 1);
    CHECK(r.aica.reg16(A::kDmeaHi) == 0);
    CHECK(r.aica.reg16(A::kDmeaLo) == 0x1000);
    CHECK(r.aica.reg16(A::kDrga) == A::kDmeaHi);
    CHECK(r.aica.reg16(A::kDlg) == 20);
    for (int i = 0; i < 3; ++i) r.aica.sample_tick();
    CHECK(r.aica.reg16(A::kTimerA) == 0x02FF);
    r.aica.sample_tick();
    CHECK(r.aica.reg16(A::kTimerA) == 0x0200);
    r.w(A::kScire, A::kIntDmaEnd);
    r.w(A::kDrga, A::kTimerA);
    r.w(A::kDlg, 1);  // zero words still complete
    CHECK(r.aica.reg16(A::kDlg) == 0);
    CHECK(r.aica.reg16(A::kTimerA) == 0x0200);
    CHECK((r.aica.reg16(A::kScipd) & A::kIntDmaEnd) != 0);
}

#ifdef DREAM_NETPLAY
TEST_CASE("aica: internal DMA reports both wave pages and saves their pre-write bytes") {
    using Memory = dream::mem::DcMemory;
    struct WaveLog final : dream::mem::WriteWatch {
        std::array<std::uint64_t, Memory::kAramSize / Memory::kAudioPage> seen{};
        WriteWatch* previous = active;
        Memory& memory;
        dream::Checkpoint undo;
        explicit WaveLog(Memory& m) : memory(m) {
            ranges[static_cast<unsigned>(dream::mem::Bank::Aram)] = {m.aram(), Memory::kAramSize,
                                                                     seen.data()};
            active = this;
        }
        ~WaveLog() { active = previous; }
        void capture(dream::mem::Bank, unsigned index) override {
            undo.bytes(memory.aram() + index * block, block);
        }
    };
    Rig r;
    auto& m = r.sys.memory;
    constexpr unsigned wave = 0x00800000u + Memory::kAudioPage - 4;
    m.write32(wave, 0x12345678);
    m.write32(wave + 4, 0x90ABCDEF);
    WaveLog log(m);
    r.w(A::kDmeaLo, Memory::kAudioPage - 4);
    r.w(A::kDrga, 0x3000);
    r.w(A::kDlg, 9);
    CHECK(r.aica.take_audio_pages().none());
    SUBCASE("copy") {
        r.w(A::kDlg, 0x8009);
        CHECK(m.read32(wave) == 0x5678);
        CHECK(m.read32(wave + 4) == 0xCDEF);
    }
    SUBCASE("clear") {
        r.w(A::kDrga, 0xB000);
        r.w(A::kDlg, 0x8009);
        CHECK(m.read32(wave) == 0);
        CHECK(m.read32(wave + 4) == 0);
    }
    const auto pages = r.aica.take_audio_pages();
    CHECK(pages.count() == 2);
    CHECK(pages[0]);
    CHECK(pages[1]);
    log.undo.restore();
    CHECK(m.read32(wave) == 0x12345678);
    CHECK(m.read32(wave + 4) == 0x90ABCDEF);
}
#endif

TEST_CASE("mixer: a keyed-on looping PCM channel sounds, then releases to silence") {
    Rig r;
    r.square_wave(0x1000, 64, 8000);
    r.program_channel(0x1000, 64);
    CHECK(r.aica.mixer.active_channels() == 0);
    r.key_on();
    CHECK(r.aica.mixer.key_ons == 1);
    CHECK(r.aica.mixer.active_channels() == 1);
    int peak = 0;
    for (int i = 0; i < 4000; ++i) {
        r.aica.sample_tick();
        peak = std::max(peak, std::abs(static_cast<int>(r.aica.last_left)));
    }
    CHECK(r.aica.mixer.nonzero_samples > 3000);
    CHECK(peak > 1000);
    CHECK(r.aica.last_left == r.aica.last_right);  // centre pan
    // Monitor registers follow the channel: CA advances, SGC reports the envelope state.
    r.w(0x280C, 0);  // MSLC 0
    CHECK(r.aica.read(A::kRegBase + 0x2814, 2) < 64);
    r.key_off();
    CHECK(r.aica.mixer.key_offs == 1);
    for (int i = 0; i < 20000; ++i) r.aica.sample_tick();
    CHECK(r.aica.mixer.active_channels() == 0);
    CHECK(r.aica.last_left == 0);
    CHECK(r.aica.last_right == 0);
}

TEST_CASE("mixer: a 32-bit store to the first register keys the channel on and off") {
    // The ARM7DI has no halfword store, so a sound driver writes KYONEX with STR.
    Rig r;
    r.square_wave(0x1000, 64, 8000);
    r.program_channel(0x1000, 64);
    r.w(0x00, r.ctrl | (1u << 14) | (1u << 15), 4);
    CHECK(r.aica.mixer.key_ons == 1);
    CHECK(r.aica.mixer.active_channels() == 1);
    r.w(0x00, r.ctrl | (1u << 15), 4);
    CHECK(r.aica.mixer.key_offs == 1);
}

TEST_CASE("mixer: pan moves the signal between the channels") {
    Rig r;
    r.square_wave(0x1000, 64, 8000);
    r.program_channel(0x1000, 64);
    r.w(0x24, (15u << 8) | 0x1Fu);  // DIPAN 0x1F: right fully attenuated
    r.key_on();
    long long left = 0, right = 0;
    for (int i = 0; i < 4000; ++i) {
        r.aica.sample_tick();
        left += std::abs(static_cast<int>(r.aica.last_left));
        right += std::abs(static_cast<int>(r.aica.last_right));
    }
    CHECK(left > 0);
    CHECK(right == 0);
}

TEST_CASE("mixer: noise source and idle DSP") {
    Rig r;
    r.program_channel(0x1000, 64, /*noise=*/true);
    r.key_on();
    for (int i = 0; i < 2000; ++i) r.aica.sample_tick();
    CHECK(r.aica.mixer.nonzero_samples > 1000);
    CHECK_FALSE(r.aica.mixer.dsp_running());
    // A non-empty DSP programme starts the DSP on the next sample.
    r.w(0x3400, 0x0100);  // MPRO[0]: TWT
    r.aica.sample_tick();
    CHECK(r.aica.mixer.dsp_running());
}

TEST_CASE("mixer: only trailing DSP zeros may be skipped, including after restore") {
    Rig r;
    for (unsigned i = 0; i < 128; ++i) r.w(0x4004 + i * 8, 0x100 + i);  // TEMP high words
    r.aica.sample_tick();
    CHECK_FALSE(r.aica.mixer.dsp_running());

    // A single EWT at each possible last step sees the preceding zero step's ACC.
    // At step zero there is no preceding step. Each active sample advances MDEC_CT.
    unsigned tap = 1;
    for (unsigned step = 0; step < 128; ++step) {
        if (step)
            r.w(0x3408 + (step - 1) * 16, 0);
        r.w(0x3408 + step * 16, 0x1000);  // EWT to EFREG[0]
        r.aica.sample_tick();
        REQUIRE(r.aica.mixer.dsp_running());
        CHECK(r.aica.reg16(0x4580) == (step ? 0x100u + tap : 0u));
        tap = (tap + 127) & 127;
    }

    // Both saved and live programmes are clean. Restoring the long one must
    // invalidate the cached length even without a subsequent MPRO write.
    dream::Checkpoint full;
    r.aica.capture(full);
    r.w(0x3BF8, 0);
    r.w(0x3408, 0x1000);
    r.aica.sample_tick();
    CHECK(r.aica.reg16(0x4580) == 0);
    full.restore();
    r.aica.sample_tick();
    CHECK(r.aica.reg16(0x4580) == 0x101);
    r.w(0x3BF8, 0);
    r.aica.sample_tick();
    CHECK_FALSE(r.aica.mixer.dsp_running());
    CHECK(r.aica.reg16(0x4580) == 0);
}

TEST_CASE("mixer: interior DSP zeros keep coefficient indices, RAM parity and read latency") {
    Rig r;
    r.w(0x400C, 0x0100);  // TEMP[1] = 0x010000, initial ring counter = 1
    r.w(0x2804, 2);       // ring base 0x1000
    auto* ram = r.sys.memory.aram();
    ram[0x1002] = 0;
    ram[0x1003] = 0x10;  // packed 0x1000 decodes to 0x100000

    // Steps 0..6 produce the same ACC. Step 7 saves that value to effect 0
    // and RAM, reads the old RAM word and uses COEF[7] for the next ACC.
    r.w(0x3000 + 7 * 4, 0x4000);
    r.w(0x3404 + 7 * 16, 0x2000);  // YSEL = coefficient
    r.w(0x3408 + 7 * 16, 0x7000);  // EWT, MRD, MWT
    r.w(0x3408 + 8 * 16, 0x1100);  // EWT to effect 1
    r.w(0x3404 + 9 * 16, 0x0040);  // IWT to MEMS[0], two steps after MRD
    r.aica.sample_tick();
    CHECK(r.aica.reg16(0x4580) == 0x0100);
    CHECK(r.aica.reg16(0x4584) == 0x0180);
    CHECK(ram[0x1002] == 0);
    CHECK(ram[0x1003] == 0x30);
    CHECK(r.aica.arm_reg_read(0x4404, 2) == 0x1000);
}

TEST_CASE("mixer: the CPUs and DSP share the DSP data registers") {
    Rig r;
    const auto read = [&](std::uint32_t offset, unsigned size = 2) {
        return r.aica.read(A::kRegBase + offset, size);
    };

    r.aica.arm_reg_write(0x43F8, 0x123456CD, 4);  // TEMP[127] low 8 bits
    r.w(0x43FC, 0x5A98);                          // TEMP[127] high 16 bits
    r.w(0x43FD, 0x80, 1);                         // replace only the high byte
    r.w(0x43F9, 0xFF, 1);                         // unused byte of the low field
    r.w(0x43FA, 0xFFFF);                          // unused upper halfword
    CHECK(read(0x43F8, 4) == 0xCD);
    CHECK(read(0x43FA) == 0);
    CHECK(r.aica.arm_reg_read(0x43FC, 2) == 0x8098);

    r.w(0x44F8, 0xFFFF);  // MEMS[31] low 8 bits
    r.w(0x44FC, 0xABCD);
    CHECK(read(0x44F8) == 0xFF);
    CHECK(read(0x44FC) == 0xABCD);
    r.w(0x4578, 0xFFFF);  // MIXS[15] low 4 bits
    r.w(0x457C, 0xFEDC);
    CHECK(read(0x4578) == 0xF);
    CHECK(read(0x457C) == 0xFEDC);

    // The DSP reads TEMP[127] on step 0, then copies it to TEMP[1] and EFREG[0].
    r.w(0x3400, 126u << 9);  // TRA + initial MDEC_CT (1)
    r.w(0x3410, 0x0100);     // TWT, TWA = 0
    r.w(0x3418, 0x1000);     // EWT, EWA = 0
    r.aica.sample_tick();
    CHECK(read(0x4008) == 0xCD);
    CHECK(read(0x400C) == 0x8098);
    CHECK(read(0x4580) == 0x8098);

    r.aica.arm_reg_write(0x4008, 0, 4);
    r.aica.arm_reg_write(0x400C, 0, 4);
    r.w(0x3400, 1u << 9);  // read TEMP[1] after the DSP's ring counter advances
    r.aica.sample_tick();
    CHECK(read(0x4580) == 0);
}

TEST_CASE("aica: loading a checkpoint twice resumes the exact stream and timer phase") {
    Rig r;
    r.program_channel(0x1000, 64, /*noise=*/true);
    r.w(0x1C, 0x5C07);  // enable pitch and amplitude modulation
    r.w(A::kTimerA, 0x04E0);
    r.w(0x43FC, 0x3678);  // high bits of DSP TEMP[127]
    r.key_on();
    for (int i = 0; i < 257; ++i) r.aica.sample_tick();
    r.aica.arm.set_reg(8, 0x12345678u);
    dream::Checkpoint slot;
    r.aica.capture(slot);
    const auto play = [&] {
        std::array<std::int16_t, 527> samples{};
        for (auto& sample : samples) {
            r.aica.sample_tick();
            sample = r.aica.last_left;
        }
        return samples;
    };
    const auto expected = play();
    const auto timer = r.aica.reg16(A::kTimerA);
    REQUIRE(expected != decltype(expected){});
    for (int i = 0; i < 2; ++i) {
        r.aica.reset();
        r.aica.arm.set_reg(8, 0);
        slot.restore();
        CHECK(r.aica.arm.reg(8) == 0x12345678u);
        CHECK(r.aica.read(A::kRegBase + 0x43FC, 2) == 0x3678u);
        CHECK(play() == expected);
        CHECK(r.aica.reg16(A::kTimerA) == timer);
    }
}

TEST_CASE("aica: local saves omit the attack cache and restore an attack in progress") {
    using dream::Checkpoint;
    using dream::aica::EnvelopeLayout;
    Rig r;
    r.square_wave(0x1000, 64, 12000);
    r.program_channel(0x1000, 64);
    r.w(0x10, 18);
    r.w(0x14, 31 | (2 << 10));  // KRS 2
    r.w(0x18, (15 << 11) | 512);  // OCT -1, FNS bit 9: effective rate 39
    r.key_on();
    for (int i = 0; i < 16; ++i) r.aica.sample_tick();

    Checkpoint local, extended;
    r.aica.capture(local);
    r.aica.capture(extended, EnvelopeLayout::WithRate);
    REQUIRE(local.image()->size() == 44249);
    REQUIRE(extended.image()->size() == local.image()->size() + 64 * 4);
    const auto play = [&] {
        std::array<std::int16_t, 512> samples{};
        for (auto& sample : samples) {
            r.aica.sample_tick();
            sample = r.aica.last_left;
        }
        return samples;
    };
    const auto expected = play();
    REQUIRE(expected != decltype(expected){});
    for (auto format : {EnvelopeLayout::Compact, EnvelopeLayout::WithRate}) {
        r.w(0x10, 31);  // Leave a different reciprocal index in the live channel.
        r.w(0x14, 31);
        r.w(0x18, 0);
        Checkpoint read(format == EnvelopeLayout::Compact ? local.image() : extended.image());
        r.aica.capture(read, format);
        read.restore();
        Checkpoint saved, peer;
        r.aica.capture(saved);
        r.aica.capture(peer, EnvelopeLayout::WithRate);
        CHECK(*saved.image() == *local.image());
        CHECK(*peer.image() == *extended.image());
        CHECK(play() == expected);
    }
}

TEST_CASE("aica: probing a slot layout discards rejected restore actions and checks the tail") {
    using dream::Checkpoint;
    using dream::aica::EnvelopeLayout;
    Rig r;
    std::uint32_t prefix = 123, suffix = 456;
    Checkpoint old;
    old.keep(prefix);
    r.aica.capture(old, EnvelopeLayout::WithRate);
    old.keep(suffix);
    prefix = suffix = 0;
    bool applied = false;
    Checkpoint read(old.image());
    read.keep(prefix);
    const auto bind = [&](EnvelopeLayout format) {
        r.aica.capture(read, format);
        read.keep(suffix);
    };
    REQUIRE_FALSE(read.try_read_tail([&] {
        read.on_restore([&] { applied = true; });
        bind(EnvelopeLayout::Compact);
    }));
    CHECK(prefix == 0);
    CHECK(suffix == 0);
    bind(EnvelopeLayout::WithRate);
    read.restore();
    CHECK_FALSE(applied);
    CHECK(prefix == 123);
    CHECK(suffix == 456);
}

TEST_CASE("mixer: identical inputs give identical output") {
    Rig a, b;
    for (Rig* r : {&a, &b}) {
        r->square_wave(0x1000, 64, 8000);
        r->program_channel(0x1000, 64);
        r->key_on();
    }
    for (int i = 0; i < 3000; ++i) {
        a.aica.sample_tick();
        b.aica.sample_tick();
        REQUIRE(a.aica.last_left == b.aica.last_left);
    }
    dream::Checkpoint left, right;
    a.aica.mixer.capture(left);
    b.aica.mixer.capture(right);
    CHECK(*left.image() == *right.image());
}

TEST_CASE("mixer: music, effects and speech follow their samples across slot reuse") {
    Rig r;
    r.square_wave(0x1000, 64, 8000);
    r.square_wave(0x2000, 64, 4000);
    r.square_wave(0x3000, 64, 2000);
    r.program_channel(0x1000, 64);
    for (unsigned i = 1; i < 3; ++i) {
        const auto base = 0x80 * i;
        for (unsigned reg = 0; reg <= 0x28; reg += 4) r.w(base + reg, r.aica.reg16(reg));
        r.w(base + 4, 0x1000 * (i + 1));
        r.w(base, r.ctrl | (1u << 14));
    }
    r.key_on();
    auto& mixer = r.aica.mixer;
    REQUIRE(mixer.active_channels() == 3);
    dream::AudioSources sources{{0x1000, 0x4000}, {0x3000}};
    const auto play = [&](dream::AudioLevels levels) {
        mixer.set_output_levels(levels, sources);
        for (int i = 0; i < 256; ++i) r.aica.sample_tick();
        return std::abs(static_cast<int>(r.aica.last_left));
    };
    const int full = play({});
    REQUIRE(full > 1000);
    const int music = play({100, 100, 0, 0});
    const int effects = play({100, 0, 100, 0});
    const int voice = play({100, 0, 0, 100});
    CHECK(music > effects);
    CHECK(effects > voice);
    CHECK(voice > 0);
    CHECK(std::abs(music + effects + voice - full) <= 2);
    CHECK(std::abs(play({100, 0, 0, 50}) - voice / 2) <= 1);
    CHECK(play({50, 100, 100, 100}) == full / 2);
    CHECK(play({0, 100, 100, 100}) == 0);
    CHECK(play({100, 0, 0, 0}) == 0);
    CHECK(play({}) == full);
    CHECK(mixer.active_channels() == 3);
    CHECK(mixer.key_ons == 3);
    // Both a bank change and a register write must reclassify a playing slot.
    sources.voices[0] = 0x2000;
    CHECK(play({100, 0, 0, 100}) == effects);
    r.w(0x84, 0x3000);
    CHECK(play({100, 0, 0, 100}) == 0);
    r.w(0x84, 0x2000);
    CHECK(play({100, 0, 0, 100}) == effects);
    // A muted voice should not leave a full-volume copy on the shared DSP send.
    r.w(0xa0, 15u << 4);
    play({});
    CHECK(mixer.dsp_state_read(0x4504, 2) != 0);
    play({100, 100, 100, 0});
    CHECK(mixer.dsp_state_read(0x4504, 2) == 0);
}

TEST_CASE("mixer: skip_output skips mixing and DSP while advancing channel state") {
    Rig full, skipped;
    for (Rig* r : {&full, &skipped}) {
        r->square_wave(0x1000, 64, 8000);
        r->program_channel(0x1000, 64);
        // Enable a 2-step DSP programme whose step 1 writes into ARAM (mwt).
        r->w(0x3400 + 2 * 4, 0x1000u);        // step 0: ewt
        r->w(0x3400 + 7 * 4, 0x4000u);        // step 1: mwt
        r->w(0x2804, 0);                      // RBP=0, RBL=0 (8192 words)
        r->w(0x280C, 0);                      // MSLC 0
        r->key_on();
    }
    // Seed ARAM word at (MDEC_CT=1) << 1 so a DSP write changes it.
    std::uint8_t* skipped_aram = skipped.sys.memory.aram();
    skipped_aram[2] = 0x5Au;
    skipped_aram[3] = 0xA5u;
    skipped.aica.mixer.set_skip_output(true);
    CHECK(skipped.aica.mixer.skip_output());

    for (int i = 0; i < 1000; ++i) {
        full.aica.sample_tick();
        skipped.aica.sample_tick();
        REQUIRE(skipped.aica.last_left == 0);
        REQUIRE(skipped.aica.last_right == 0);
    }
    CHECK(full.aica.mixer.nonzero_samples > 500);
    CHECK(skipped.aica.mixer.nonzero_samples == 0);
    CHECK(skipped.aica.mixer.samples == full.aica.mixer.samples);
    CHECK(skipped.aica.mixer.active_channels() == full.aica.mixer.active_channels());
    CHECK(skipped.aica.read(A::kRegBase + 0x2814, 2) == full.aica.read(A::kRegBase + 0x2814, 2));
    CHECK(skipped.aica.read(A::kRegBase + 0x2810, 2) == full.aica.read(A::kRegBase + 0x2810, 2));
    // DSP stayed untouched while skip_output was active, including ARAM and dirty state.
    CHECK(skipped_aram[2] == 0x5Au);
    CHECK(skipped_aram[3] == 0xA5u);
    CHECK_FALSE(skipped.aica.mixer.dsp_running());

    // Capturing from a skipped mixer into a playback mixer keeps the receiver's own policy.
    Rig playback;
    dream::Checkpoint save;
    skipped.aica.mixer.capture(save);
    dream::Checkpoint restore(save.image());
    playback.aica.mixer.capture(restore);
    restore.restore();
    CHECK_FALSE(playback.aica.mixer.skip_output());

    // Disabling skip_output compiles the pending DSP programme and resumes audio output.
    skipped.aica.mixer.set_skip_output(false);
    for (int i = 0; i < 200; ++i) skipped.aica.sample_tick();
    CHECK(skipped.aica.mixer.dsp_running());
    CHECK(skipped.aica.mixer.nonzero_samples > 0);
}
