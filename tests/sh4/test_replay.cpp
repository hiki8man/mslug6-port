#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "dream/runtime/devinterp/replay.h"
#include "dream/runtime/sh4/abi.h"

#include "doctest.h"
#include "replay_bus.h"

namespace {
using namespace dream;
constexpr std::uint32_t kEntry = 0x8c070000u, kRegister = 0x00501000u, kDma = 0x8c080000u;

struct Device final : mem::MmioHandler {
    mem::DcMemory m;
    sh4::Ctx c{};
    devinterp::Replay check{c, m};
    unsigned reads = 0, writes = 0, bursts = 0;
    std::array<std::uint32_t, 8> packet{};
    bool corrupt = false;

    Device() {
        std::ifstream image(std::filesystem::path(u8"" DREAM_REPLAY_IMAGE), std::ios::binary);
        auto pc = kEntry;
        for (char byte; image.get(byte);) m.write8(pc++, static_cast<std::uint8_t>(byte));
        REQUIRE(pc == kEntry + 24);
        m.map_mmio(kRegister, kRegister + 15, this);
        m.map_mmio(0x10000000u, 0x1000003fu, this);
        m.set_qacr(0, 0x10);
        m.set_qacr(1, 0x10);
        c.pc = kEntry;
        c.pr = kEntry + 256;
        c.next_event = UINT64_MAX;
        c.r[4] = kRegister;
        c.r[5] = kRegister + 8;
        c.r[6] = 0xe0000000u;
        c.r[7] = kDma;
        check.stop_on_divergence = false;
        devinterp::set_replay(&check);
    }

    std::uint32_t read(std::uint32_t, unsigned) override { return ++reads; }
    void write(std::uint32_t, std::uint32_t v, unsigned) override {
        ++writes;
        m.write32(kDma, v + 55);  // nested device access, not another guest instruction
        if (corrupt)
            m.sq_write32(c.r[6] + 28, 0xdeadbeefu);
    }
    void write_burst(std::uint32_t, const std::uint32_t* words) override {
        ++bursts;
        std::memcpy(packet.data(), words, 32);
    }
};

TEST_CASE("replay: AOT MMIO and both complete SQ packets reach hardware once") {
    for (bool self_check : {false, true}) {
        Device d;
        d.check.self_check = self_check;
        for (unsigned q = 0; q < 2; ++q) {
            d.c.r[6] = 0xe0000000u + 32 * q;
            for (unsigned i = 1; i < 8; ++i) d.m.sq_write32(d.c.r[6] + 4 * i, 17 * q + i);
            gen::replay_bus(d.c, d.m);
            CHECK(d.c.r[0] == 2 * q + 1);
            CHECK(d.c.r[1] == 2 * q + 56);
            CHECK(d.c.r[2] == 2 * q + 2);
            CHECK(d.packet[0] == d.c.r[1]);
            for (unsigned i = 1; i < 8; ++i) CHECK(d.packet[i] == 17 * q + i);
        }
        CHECK(d.reads == 4);
        CHECK(d.writes == 2);
        CHECK(d.bursts == 2);
        CHECK(d.check.compared == 2);
        CHECK(d.check.bus_calls == 2);
        CHECK(d.check.sq_bursts == 2);
        CHECK(d.check.divergences().empty());
        CHECK(d.m.stable_poll_address(kDma, 4));
    }
}

TEST_CASE("replay: FMOV in each SZ mode preserves split MMIO transactions") {
    for (unsigned sz : {0u, 1u}) {
        Device d;
        d.c.fpscr = sz ? sh4::FPSCR_SZ : 0;
        gen::replay_pair(d.c, d.m);
        CHECK(d.reads == 1 + sz);
        CHECK(d.writes == 1 + sz);
        CHECK(d.check.compared == 1);
        CHECK(d.check.divergences().empty());
    }
}

TEST_CASE("replay: the eighth SQ lane is checked even if the guest only wrote the first") {
    Device d;
    d.corrupt = true;
    gen::replay_bus(d.c, d.m);
    REQUIRE(d.check.divergences().size() == 1);
    CHECK(d.check.divergences().front().what.find("SQ word 7") != std::string::npos);
    CHECK(d.bursts == 1);
    CHECK(d.packet[7] == 0xdeadbeefu);
}

TEST_CASE("replay: a wrong MMIO store is reported without forwarding it") {
    Device d;
    d.m.write16(kEntry + 2, 0x2522);  // interpreter alone stores r2 instead of r0
    gen::replay_bus(d.c, d.m);
    CHECK(d.writes == 1);
    CHECK(d.m.read32(kDma) == 56);
    CHECK(d.c.r[1] == 56);
    bool mismatch = false;
    for (const auto& item : d.check.divergences())
        mismatch |= item.what.find("store at transaction 1") != std::string::npos;
    CHECK(mismatch);
}

TEST_CASE("replay: a wrong RAM read before a runaway branch is a mismatch, not a skip") {
    Device d;
    d.m.write16(kEntry, 0x6072);      // mov.l @r7,r0 instead of destructive MMIO
    d.m.write16(kEntry + 2, 0xaffe);  // bra to self
    d.m.write16(kEntry + 4, 9);
    gen::replay_bus(d.c, d.m);
    CHECK(d.check.compared == 1);
    REQUIRE(d.check.divergences().size() == 1);
    CHECK(d.check.divergences().front().what.find("bus transaction 0") != std::string::npos);
    CHECK(d.reads == 2);
    CHECK(d.bursts == 1);
}

TEST_CASE("replay: a nested call with the same entry cannot finish the outer comparison") {
    Device d;
    sh4::Hooks* saved = sh4::hooks();
    d.m.spin_skip = true;
    d.check.enter(kEntry);
    CHECK_FALSE(d.m.stable_poll_address(kDma, 4));
    gen::replay_bus(d.c, d.m);
    CHECK(d.check.compared == 0);
    ++d.c.cycles;
    d.check.exit(kEntry);
    CHECK(d.m.stable_poll_address(kDma, 4));
    CHECK(d.m.spin_skip);
    CHECK(sh4::hooks() == saved);
    CHECK(d.check.compared == 1);
    REQUIRE(d.check.divergences().size() == 1);
    CHECK(d.check.divergences().front().what.find("cycles") != std::string::npos);
    CHECK(d.c.cycles == 12);
}

TEST_CASE("replay: interrupt boundaries and traps are never sent to the live scheduler twice") {
    Device d;
    auto* saved = sh4::hooks();
    d.c.next_event = 0;
    gen::replay_bus(d.c, d.m);  // entry poll on the live path
    CHECK(d.check.skipped_interrupt == 1);
    CHECK(d.c.next_event == UINT64_MAX);
    d.m.write16(kEntry, 0xc309);  // TRAPA in the interpreter alone
    gen::replay_bus(d.c, d.m);
    CHECK(d.check.skipped_interrupt == 2);
    d.check.enter(kEntry);
    --d.c.next_event;  // rescheduling without a delivered IRQ
    d.check.exit(kEntry);
    CHECK(d.check.skipped_interrupt == 3);
    CHECK(d.check.compared == 0);
    CHECK(d.bursts == 2);
    CHECK(sh4::hooks() == saved);
    CHECK(d.m.stable_poll_address(kDma, 4));
}

TEST_CASE("replay: unwind, unsupported code and overflow restore the live fast paths") {
    Device d;
    try {
        sh4::ReplayScope call(kEntry, 0);
        throw sh4::NonLocalReturn{kEntry};
    } catch (const sh4::NonLocalReturn&) {
    }
    CHECK(d.check.skipped_nonlocal == 1);
    d.check.enter(kEntry);
    d.m.write16(kEntry, 0);  // cannot obtain the original code from post-call RAM
    d.check.exit(kEntry);
    CHECK(d.check.skipped_device == 1);
    d.check.enter(kEntry);
    for (std::size_t i = 0; i <= devinterp::Replay::kJournalLimit; ++i) d.m.read32(kRegister);
    d.check.exit(kEntry);
    CHECK(d.check.skipped_too_long == 1);
    CHECK(d.reads == devinterp::Replay::kJournalLimit + 1);
    CHECK(d.check.compared == 0);
    CHECK(d.m.stable_poll_address(kDma, 4));
}
}  // namespace
