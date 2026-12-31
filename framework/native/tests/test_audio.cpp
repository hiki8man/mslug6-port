#include <array>
#include <cstdint>
#include <cstring>

#include "dream/runtime/mem/dc_memory.h"
#include "dream/runtime/mem/write_watch.h"

#include "doctest.h"
#include "native/audio.h"
#include "native/helpers.h"
#include "native/sdk.h"

namespace {

using dream::mem::DcMemory;
using dream::native::audio::adxt_get_stat;
using dream::native::audio::CommandBinding;
using dream::native::audio::Fallback;
using dream::native::audio::prepare_command;
using dream::native::audio::stream_flag_01;
using dream::native::audio::stream_flag_02;
using dream::native::timing::Path;
using dream::sh4::Ctx;

constexpr Path kCommand{22, 7, 13, 0, 1, 7};
constexpr Path kStatus{2};

constexpr CommandBinding kBinding{0x8c000100u, 0x8c000602u};
constexpr std::uint32_t kWork = 0x0c000200u;
constexpr std::uint32_t kSource = 0xac000300u;
constexpr std::uint32_t kStack = 0x8c000420u;
constexpr std::uint32_t kRing = 0x8c001000u;

Ctx setup(DcMemory& m) {
    Ctx c{};
    for (unsigned i = 0; i < 16; ++i) c.r[i] = 0xdead0000u + i;
    c.r[4] = kSource;
    c.r[15] = kStack;
    c.pc = 0x12345678u;
    c.pr = 0x1234567cu;
    c.cycles = 200;
    c.next_event = 251;
    c.sr = 0x40000342u;
    c.t = 1;
    m.write32(kBinding.state_ptr, kWork);
    m.write32(kWork + 16, kRing);
    m.write32(kWork + 20, 256);
    m.write32(kWork + 24, 13);
    m.write32(kWork + 28, 0);
    m.write32(kSource, 0x01234567u);
    return c;
}

TEST_CASE("ADXT status reads a fresh signed byte in the return delay slot") {
    DcMemory m;
    auto c = setup(m);
    for (unsigned value = 0; value < 256; ++value) {
        m.write8(kSource + 1, static_cast<std::uint8_t>(value));
        c.next_event = c.cycles + 3;
        auto expected = c;
        expected.r[0] = value < 128 ? value : value - 256u;
        expected.cycles += 2;
        REQUIRE(adxt_get_stat(c, m, kStatus));
        CHECK(std::memcmp(&c, &expected, sizeof(c)) == 0);
        CHECK(m.read8(kSource + 1) == value);
    }
    for (auto delta : {0u, 1u, 2u}) {
        c.next_event = c.cycles + delta;
        const auto before = c;
        CHECK_FALSE(adxt_get_stat(c, m, kStatus));
        CHECK(std::memcmp(&before, &c, sizeof(c)) == 0);
    }
    c.next_event = UINT64_MAX;
    for (auto addr : {0u, 0x8cffffffu, 0xa0800000u, 0xffffffffu}) {
        c.r[4] = addr;
        const auto before = c;
        CHECK_FALSE(adxt_get_stat(c, m, kStatus));
        CHECK(std::memcmp(&before, &c, sizeof(c)) == 0);
    }
    CHECK(m.faults().total() == 0);
}

TEST_CASE("Stream queries normalize independent status bits and preserve the saved return word") {
    DcMemory m;
    for (unsigned bit : {0u, 1u}) {
        const Path costs{4, 8 + bit};
        const auto query = bit == 0 ? stream_flag_01 : stream_flag_02;
        for (unsigned flags : {0u, 1u, 3u, 2u, 0xfcu, 0xffu}) {
            auto c = setup(m);
            c.next_event = c.cycles + 13 + bit;
            m.write8(kSource + 1, static_cast<std::uint8_t>(flags));
            m.write32(kStack - 4, 0);
            auto expected = c;
            expected.r[0] = expected.r[4] = (flags >> bit) & 1u;
            expected.t = 0;
            expected.cycles += 12 + bit;
            auto reason = Fallback::Budget;
            REQUIRE(query(c, m, costs, &reason));
            CHECK(reason == Fallback::None);
            CHECK(std::memcmp(&expected, &c, sizeof(c)) == 0);
            CHECK(m.read32(kStack - 4) == c.pr);
            CHECK(m.read8(kSource + 1) == flags);
        }
        auto c = setup(m);
        c.r[4] = kStack - 4;
        c.pr = 0x00000300u;
        m.write32(kStack - 4, 0);
        REQUIRE(query(c, m, costs, nullptr));
        CHECK(c.r[0] == 1u);

        const auto reject = [&](Ctx input, Fallback why) {
            const auto before = input;
            auto reason = Fallback::None;
            CHECK_FALSE(query(input, m, costs, &reason));
            CHECK(reason == why);
            CHECK(std::memcmp(&before, &input, sizeof(input)) == 0);
            CHECK(m.read32(kStack - 4) == 0x00000300u);
        };
        c = setup(m);
        for (auto when = c.cycles; when <= c.cycles + 12 + bit; ++when) {
            auto limited = c;
            limited.next_event = when;
            reject(limited, Fallback::Budget);
        }
        m.hash_writes = true;
        reject(c, Fallback::Tracing);
        m.hash_writes = false;
        auto invalid = c;
        invalid.r[4] = 0;
        reject(invalid, Fallback::Arguments);
        invalid = c;
        invalid.r[15] = 0xe0000004u;
        reject(invalid, Fallback::Arguments);
        dream::native::sdk::set_enabled(dream::native::sdk::Module::Audio, false);
        reject(c, Fallback::Disabled);
        dream::native::sdk::set_enabled(dream::native::sdk::Module::Audio, true);
    }
    CHECK(m.faults().total() == 0);
}

TEST_CASE("Command prefix leaves exact registers and stack for the translated payload copy") {
    DcMemory m;
    for (auto cursor : {0u, 17u, 255u}) {
        for (auto mask : {0x40u, 0xf0u}) {
            auto c = setup(m);
            c.sr |= mask;
            m.write32(kWork + 28, cursor);
            const auto slot = kRing + 32 * cursor;
            for (unsigned i = 0; i < 8; ++i) m.write32(slot + i * 4, 100 + i);
            auto expected = c;
            expected.r[0] = 0x400003f3u;
            expected.sr = expected.r[0];
            expected.r[1] = slot + 8;
            expected.r[2] = kSource;
            expected.r[3] = kBinding.copy_entry;
            expected.r[5] = 256;
            expected.r[6] = 0;
            expected.r[7] = 13;
            expected.r[12] = slot;
            expected.r[13] = 0;
            expected.r[14] = kWork + 8;
            expected.r[15] -= 20;
            expected.t = cursor == 255;
            expected.cycles += cursor == 255 ? 43 : 42;
            if (mask != 0xf0u)
                expected.next_event = 0;
            auto reason = Fallback::Arguments;
            REQUIRE(prepare_command(c, m, kBinding, kCommand, &reason));
            CHECK(reason == Fallback::None);
            CHECK(std::memcmp(&expected, &c, sizeof(c)) == 0);
            CHECK(m.read32(kStack - 4) == 0xdead000eu);
            CHECK(m.read32(kStack - 8) == 0xdead000du);
            CHECK(m.read32(kStack - 12) == 0xdead000cu);
            CHECK(m.read32(kStack - 16) == c.pr);
            CHECK(m.read32(kStack - 20) == (mask >> 4));
            CHECK(m.read32(kWork + 24) == 13u);
            CHECK(m.read32(kWork + 28) == ((cursor + 1) & 255u));
            CHECK(m.read32(slot) == 1u);
            for (unsigned i = 1; i < 8; ++i) CHECK(m.read32(slot + i * 4) == 100 + i);
        }
    }
}

TEST_CASE("Command prefix distinguishes a taken branch from the wrap store") {
    DcMemory m;
    constexpr Path costs{28, 7, 9, 2, 1, 6};
    for (unsigned cursor : {0u, 255u}) {
        auto c = setup(m);
        const auto begin = c.cycles;
        m.write32(kWork + 28, cursor);
        c.next_event = begin + 28 + 7 + 9 + 2 + 6;
        CHECK_FALSE(prepare_command(c, m, kBinding, costs));
        CHECK(m.read32(kWork + 28) == cursor);
        CHECK(c.cycles == begin);
        ++c.next_event;
        REQUIRE(prepare_command(c, m, kBinding, costs));
        CHECK(c.cycles == begin + 28 + 7 + 9 + (cursor ? 1 : 2));
        CHECK(m.read32(kWork + 28) == (cursor ? 0u : 1u));
    }
}

TEST_CASE("Command fallback preserves the queue and frame even on wrap, alias or deadline") {
    DcMemory m;
    auto c = setup(m);
    const auto reject = [&](Ctx input, Fallback why, CommandBinding binding = kBinding) {
        const auto before = input;
        std::array<std::uint8_t, 0x3000> ram;
        std::memcpy(ram.data(), m.ram(), ram.size());
        auto reason = Fallback::None;
        CHECK_FALSE(prepare_command(input, m, binding, kCommand, &reason));
        CHECK(reason == why);
        CHECK(std::memcmp(&before, &input, sizeof(input)) == 0);
        CHECK(std::memcmp(ram.data(), m.ram(), ram.size()) == 0);
    };
    dream::native::set_enabled(false);
    reject(c, Fallback::Disabled);
    const auto before = c;
    CHECK_FALSE(adxt_get_stat(c, m, kStatus));
    CHECK(std::memcmp(&before, &c, sizeof(c)) == 0);
    dream::native::set_enabled(true);
    dream::native::sdk::set_enabled(dream::native::sdk::Module::Audio, false);
    reject(c, Fallback::Disabled);
    CHECK_FALSE(adxt_get_stat(c, m, kStatus));
    dream::native::sdk::set_enabled(dream::native::sdk::Module::Audio, true);
    m.write32(kWork + 28, 255);
    for (auto deadline = c.cycles - 1; deadline <= c.cycles + 50; ++deadline) {
        auto input = c;
        input.next_event = deadline;
        reject(input, Fallback::Budget);
    }
    auto late = c;
    late.next_event = UINT64_MAX;
    late.cycles = UINT64_MAX - 20;
    reject(late, Fallback::Budget);
    m.journaling = true;
    reject(c, Fallback::Tracing);
    m.journaling = false;
    m.hash_writes = true;
    reject(c, Fallback::Tracing);
    m.hash_writes = false;
    reject(c, Fallback::Arguments, {0xa0800000u, kBinding.copy_entry});
    reject(c, Fallback::Arguments, {kBinding.state_ptr, 1});
    m.write32(kBinding.state_ptr, 0);
    reject(c, Fallback::Uninitialized);
    m.write32(kBinding.state_ptr, kWork);
    m.write32(kWork + 24, 256);
    reject(c, Fallback::Full);
    m.write32(kWork + 24, 0);
    m.write32(kWork + 28, 256);
    reject(c, Fallback::Arguments);
    m.write32(kWork + 28, 0);
    for (auto address : {0u, 0x8cfffffcu, 0x8c000301u, 0x8c000200u, 0x0c000400u, 0x8c000300u}) {
        m.write32(kWork + 16, address);
        reject(c, Fallback::Arguments);
    }
    CHECK(m.journal.empty());
    CHECK(m.writes_hashed == 0);
    CHECK(m.faults().total() == 0);
}

#if defined(DREAM_NETPLAY) && !defined(AW_AOT_CLIENT)
TEST_CASE("Command queue replay restores the same stack, cursor and command header") {
    using dream::mem::Bank;
    using dream::mem::WriteWatch;
    struct MemoryLog : WriteWatch {
        std::uint64_t touched = 0;
        std::array<unsigned, 3> indices{};
        std::array<std::array<std::uint8_t, block>, 3> saved{};
        unsigned n = 0;
        void capture(Bank bank, unsigned index) override {
            if (bank == Bank::Ram && n < saved.size()) {
                indices[n] = index;
                std::memcpy(saved[n].data(), ranges[0].base + index * block, block);
            }
            ++n;
        }
    } log;
    DcMemory m;
    auto c = setup(m);
    m.write32(kWork + 28, 255);
    const auto initial = c;
    log.ranges[0] = {m.ram(), 64 * WriteWatch::block, &log.touched};
    auto* previous = WriteWatch::active;
    WriteWatch::active = &log;
    const auto hit = prepare_command(c, m, kBinding, kCommand);
    WriteWatch::active = previous;
    REQUIRE(hit);
    REQUIRE(log.n == 3);
    CHECK(log.indices[0] == 4);
    CHECK(log.indices[1] == 2);
    CHECK(log.indices[2] == 47);
    std::array<std::uint8_t, 0x3000> after;
    std::memcpy(after.data(), m.ram(), after.size());
    for (unsigned i = 0; i < log.n; ++i)
        std::memcpy(m.ram() + log.indices[i] * WriteWatch::block, log.saved[i].data(),
                    WriteWatch::block);
    CHECK(m.read32(kWork + 28) == 255);
    CHECK(m.read32(kStack - 16) == 0);
    CHECK(m.read32(kRing + 255 * 32) == 0);
    auto replay = initial;
    REQUIRE(prepare_command(replay, m, kBinding, kCommand));
    CHECK(std::memcmp(&replay, &c, sizeof(c)) == 0);
    CHECK(std::memcmp(after.data(), m.ram(), after.size()) == 0);
}
#endif

}  // namespace
