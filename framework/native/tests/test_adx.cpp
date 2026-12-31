#include <array>
#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/sh4/ops.h"

#include "doctest.h"
#include "native/adx.h"
#include "native/sdk.h"

namespace {

using dream::mem::DcMemory;
using dream::native::audio::AdxChannel;
using dream::native::audio::AdxTables;
using dream::native::audio::decode_adx_block;
using dream::native::audio::Fallback;
using dream::native::timing::Path;
using dream::sh4::Ctx;
using dream::sh4::f2u;
using dream::sh4::u2f;
namespace fp = dream::sh4::fp;

constexpr Path kMono{36, 1}, kStereo{33, 0};
constexpr AdxTables kTables{0x8c001000, 0x0c001400};
constexpr unsigned kSource = 0xac000300, kOutput = 0x8c0006f0, kStack = 0x0c000100;

struct TestEnvironment {
    dream::fenv::Mode saved = dream::fenv::current();
    ~TestEnvironment() { dream::fenv::apply(saved); }
};

Ctx setup(DcMemory& m, AdxChannel channel, unsigned start = 0) {
    Ctx c{};
    const bool mono = channel == AdxChannel::Mono;
    for (unsigned i = 0; i < 16; ++i) {
        c.r[i] = 0xabcd0000 + i;
        c.fr[i] = -37.5f + static_cast<float>(i);
    }
    c.pc = 0x8c000aaa;
    c.pr = 0x8c000eee;
    c.cycles = 167;
    c.next_event = c.cycles + (mono ? 592 : 529);
    c.r[mono ? 13 : 10] = kSource;
    c.r[channel == AdxChannel::Right ? 12 : 6] = kOutput;
    c.r[mono ? 11 : 9] = 32;
    c.r[15] = kStack;
    c.r[1] = 0;
    c.fpul = c.r[4] = start == 0 ? 8192 : 7;
    c.fr[mono ? 10 : 6] = static_cast<float>(c.fpul);
    c.fr[mono ? 9 : 7] = 1.734375f;
    c.fr[8] = -0.7587890625f;
    m.write32(kStack, mono ? 0 : 0x7777);
    for (unsigned i = 0; i < 256; ++i) {
        const auto sample = [](unsigned n) {
            return f2u(static_cast<float>(n < 8 ? int(n) : int(n) - 16) * 65536.0f);
        };
        m.write32(kTables.high + i * 4, sample(i / 16));
        m.write32(kTables.low + i * 4, sample(i % 16));
    }
    for (unsigned i = 0; i < 16; ++i) m.write8(kSource + i, static_cast<std::uint8_t>(start + i));
    m.write16(kOutput - 2, 0xabcd);
    m.write16(kOutput + 64, 0xef01);
    return c;
}

TEST_CASE("ADX decodes one block into guest PCM and retains full predictor and register state") {
    TestEnvironment environment;
    DcMemory m;
    for (auto channel : {AdxChannel::Mono, AdxChannel::Left, AdxChannel::Right}) {
        const bool mono = channel == AdxChannel::Mono;
        const bool right = channel == AdxChannel::Right;
        for (auto mode : {0u, 1u, 0x40000u, 0x40001u}) {
            dream::fenv::apply(dream::fenv::from_fpscr(mode));
            for (unsigned start = 0; start < 256; start += 16) {
                auto c = setup(m, channel, start);
                c.fpscr = mode;
                // A changed table must be read from RAM, even on a repeated block.
                m.write32(kTables.low + 4 * (start + 15), f2u(-1.375f));
                auto expected = c;
                std::array<std::uint16_t, 32> pcm{};
                auto& newest = expected.fr[mono ? 6 : right ? 10 : 9];
                auto& older = expected.fr[mono ? 7 : right ? 11 : 2];
                const float scale = c.fr[mono ? 10 : 6];
                // A serial one-sample recurrence, independent of the pair loop.
                for (unsigned n = 0; n < pcm.size(); ++n) {
                    const auto base = n % 2 ? kTables.low : kTables.high;
                    const auto value = u2f(m.read32(base + 4 * (start + n / 2)));
                    const auto sum = fp::fmac(c.fr[mono ? 9 : 7], newest, fp::mul(c.fr[8], older));
                    if (n == 30)
                        expected.fr[5] = newest;
                    older = newest;
                    newest = fp::fmac(scale, value, sum);
                    expected.fpul = fp::ftrc(newest);
                    pcm[n] = static_cast<std::uint16_t>(expected.fpul >> 16);
                }
                expected.r[0] = kTables.low;
                expected.r[mono ? 1 : 14] = 4 * (start + 15);
                expected.r[mono ? 3 : 1] = 32;
                expected.r[4] = pcm.back() | ((pcm.back() & 0x8000) ? 0xffff0000u : 0);
                expected.r[mono ? 13 : 10] += 16;
                expected.r[right ? 12 : 6] += 64;
                expected.fr[0] = scale;
                expected.fr[1] = older;
                expected.fr[3] = expected.fr[4] = newest;
                expected.cycles += mono ? 591 : 528;
                expected.t = 1;

                Fallback reason = Fallback::Arguments;
                REQUIRE(decode_adx_block(c, m, channel, kTables, mono ? kMono : kStereo, &reason));
                CHECK(reason == Fallback::None);
                CHECK(std::memcmp(&expected, &c, sizeof(c)) == 0);
                for (unsigned n = 0; n < pcm.size(); ++n)
                    CHECK(m.read16(kOutput + 2 * n) == pcm[n]);
                CHECK(m.read16(kOutput - 2) == 0xabcd);
                CHECK(m.read16(kOutput + 64) == 0xef01);
                CHECK(m.read32(kStack) == (mono ? 32u : 0x7777u));
            }
        }
    }
    CHECK(m.faults().total() == 0);
}

TEST_CASE("ADX leaves the original AOT loop intact for IRQs, aliases and unsupported states") {
    DcMemory m;
    for (auto channel : {AdxChannel::Mono, AdxChannel::Left, AdxChannel::Right}) {
        const bool mono = channel == AdxChannel::Mono;
        const auto& costs = mono ? kMono : kStereo;
        const auto initial = setup(m, channel);
        const auto reject = [&](Ctx c, Fallback why, AdxTables tables = kTables) {
            const auto before = c;
            Fallback reason{};
            CHECK_FALSE(decode_adx_block(c, m, channel, tables, costs, &reason));
            CHECK(reason == why);
            CHECK(std::memcmp(&before, &c, sizeof(c)) == 0);
        };
        for (auto time = initial.cycles; time < initial.next_event; ++time) {
            auto c = initial;
            c.next_event = time;
            reject(c, Fallback::Budget);
        }
        auto c = initial;
        c.cycles = UINT64_MAX - 17;
        c.next_event = UINT64_MAX;
        reject(c, Fallback::Budget);
        for (auto mode : {dream::sh4::FPSCR_PR, dream::sh4::FPSCR_SZ, 2u}) {
            c = initial;
            c.fpscr = mode;
            reject(c, Fallback::Arguments);
        }
        for (auto output : {0xac000300u, 0x0c001020u, 0x8c001400u, 0x8cfffffeu, 0x8c000101u}) {
            c = initial;
            c.r[channel == AdxChannel::Right ? 12 : 6] = output;
            reject(c, Fallback::Arguments);
        }
        reject(initial, Fallback::Arguments, {kTables.high, 0x8cffff00u});
        c = initial;
        if (mono)
            m.write32(kStack, 2);
        else
            c.r[1] = 2;
        reject(c, Fallback::Arguments);
        m.journaling = true;
        reject(initial, Fallback::Tracing);
        m.journaling = false;
        m.hash_writes = true;
        reject(initial, Fallback::Tracing);
        m.hash_writes = false;
        CHECK(m.read32(kStack) == (mono ? 2u : 0x7777u));
        CHECK(m.read32(kOutput) == 0);
    }
    CHECK(m.writes_hashed == 0);
    CHECK(m.journal.empty());
    CHECK(m.faults().total() == 0);
}

#if defined(DREAM_NETPLAY) && !defined(AW_AOT_CLIENT)
TEST_CASE("ADX rollback records PCM crossings and the mono counter in first-write order") {
    using dream::mem::Bank;
    using dream::mem::WriteWatch;
    struct Log : WriteWatch {
        std::uint64_t seen = 0;
        std::array<unsigned, 3> indices{};
        unsigned n = 0;
        void capture(Bank bank, unsigned index) override {
            if (bank == Bank::Ram && n < indices.size())
                indices[n] = index;
            ++n;
        }
    } log;
    DcMemory m;
    auto c = setup(m, AdxChannel::Mono);
    log.ranges[0] = {m.ram(), 64 * WriteWatch::block, &log.seen};
    auto* previous = WriteWatch::active;
    WriteWatch::active = &log;
    const bool hit = decode_adx_block(c, m, AdxChannel::Mono, kTables, kMono);
    WriteWatch::active = previous;
    REQUIRE(hit);
    REQUIRE(log.n == 3);
    CHECK(log.indices[0] == 6);
    CHECK(log.indices[1] == 1);
    CHECK(log.indices[2] == 7);
}
#endif

}  // namespace
