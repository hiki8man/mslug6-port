#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <vector>

#include "dream/runtime/checkpoint.h"

#include "../src/aica/arm7_manatee.h"
#include "doctest.h"

namespace dream::aica {

struct Manatee::Probe {
    static void enter(Arm7& cpu, unsigned pc, int budget) {
        cpu.r_[R15_ARM_NEXT].I = pc;
        cpu.r_[RN_PC].I = pc + 4;
        cpu.ticks_ = -budget;
    }
    static int remaining(const Arm7& cpu) { return -cpu.ticks_; }
    static void interpret(Arm7& cpu, Byte* ram, std::uint64_t count) {
        while (count--) {
            cpu.r_[RN_PC].I = cpu.next_pc() + 8;
            ++cpu.instructions;
            cpu.step(ram);
        }
    }
};

}  // namespace dream::aica

namespace {

using namespace dream::aica;
using Probe = Manatee::Probe;
using Word = std::uint32_t;

struct DriverBus final : ArmBus {
    std::vector<std::uint8_t> ram = std::vector<std::uint8_t>(Arm7::kAramMask + 1);
    Arm7 arm{*this};
    Manatee native;

    DriverBus() { arm.set_enabled(true); }
    std::uint8_t* aram() noexcept override { return ram.data(); }
    Word arm_reg_read(Word, unsigned) override {
        FAIL("native transition crossed an MMIO read");
        return 0;
    }
    void arm_reg_write(Word, Word, unsigned) override {
        FAIL("native transition crossed an MMIO write");
    }
    void store(Word off, Word value) { std::memcpy(aram() + off, &value, sizeof(value)); }
    Word load(Word off) {
        Word value;
        std::memcpy(&value, aram() + off, sizeof(value));
        return value;
    }

    // Synthetic fixtures use zero-filled code sections and no driver data.
    // Production identification and its negative case are tested separately.
    void synthetic() { native.bound = aram(); }
    bool advance(Word pc, int budget) {
        Probe::enter(arm, pc, budget);
        return native.advance(arm, aram(), pc);
    }
};

}  // namespace

TEST_CASE("manatee: unknown image, invalidation and unconsumed queue leave execution to ARM") {
    DriverBus b;
    CHECK_FALSE(b.advance(0x194, 512));
    CHECK_FALSE(b.advance(0x19c, 512));
    b.synthetic();
    b.store(0x1c58, 0x12004);
    b.store(0x12000, 48);
    CHECK_FALSE(b.advance(0x19c, 512));
    b.store(0x12004, 48);
    b.arm.set_reg(INTR_PEND, 1);
    CHECK_FALSE(b.advance(0x19c, 512));
    b.arm.set_reg(INTR_PEND, 0);
    CHECK_FALSE(b.advance(0x19c, 98));
    CHECK(b.arm.instructions == 0);
    CHECK(Probe::remaining(b.arm) == 98);
    for (const Word addr : {0x1a4u, 0x1d20u, 0xd64u}) {
        b.ram[addr] ^= 1;
        CHECK_FALSE(b.advance(0x19c, 512));
        b.ram[addr] ^= 1;
        CHECK(b.advance(0x19c, 198));
        CHECK(b.arm.next_pc() == 0x1ac);
        CHECK(b.arm.reg(RN_LR) == 0x1ac);
        CHECK(b.arm.reg(2) == 48);
        CHECK(Probe::remaining(b.arm) == 0);
    }
    CHECK(b.arm.instructions == 78);
}

TEST_CASE("manatee: restore between command dispatch, journal wrap and acknowledgement") {
    DriverBus b;
    b.synthetic();
    b.store(0x75bc, 0x1240c);
    b.store(0x75c0, 0x12410);
    b.store(0x75a0, 0x7ff);
    b.store(0x1240c, 0x7f0);
    b.store(0x12410, 77);
    b.store(0x123f0, 0x123456fe);
    b.ram[0x12400] = 1;
    b.arm.set_reg(10, 0x123f0);
    b.arm.set_reg(11, 1);
    b.arm.set_reg(13, 0xb000);
    b.arm.set_reg(RN_LR, 0x200);
    REQUIRE(b.advance(0x72f4, 39));
    CHECK(b.arm.next_pc() == 0x7374);
    CHECK(b.arm.reg(0) == 0xfe);
    CHECK(b.arm.reg(13) == 0xaff4);

    dream::Checkpoint slot;
    b.arm.capture(slot);
    auto image = b.ram;
    for (int pass = 0; pass < 2; ++pass) {
        std::memcpy(b.aram(), image.data(), image.size());
        slot.restore();
        b.arm.instructions = 0;
        CHECK_FALSE(b.advance(0x7374, 226));
        CHECK(b.load(0x1240c) == 0x7f0);
        REQUIRE(b.advance(0x7374, 227));
        CHECK(b.load(0x1240c) == 0);
        CHECK(b.load(0x14ff0) == 0x123456fe);
        CHECK(b.load(0x14ffc) == 77);
        CHECK(b.load(0x14800) == 0xffffffff);
        CHECK(b.arm.next_pc() == 0x73e0);
        CHECK_FALSE(b.advance(0x73e0, 512));  // Actual dispatch stays interpreted.
        b.arm.set_reg(0, 0xab);
        REQUIRE(b.advance(0x7304, 66));
        CHECK(b.ram[0x14ff1] == 0xab);
        CHECK(b.load(0x123f0) == 0x12345600);
        CHECK(b.arm.reg(RN_LR) == 0x200);
        CHECK(b.arm.reg(13) == 0xb000);
        CHECK(b.arm.next_pc() == 0x7324);
        CHECK(b.ram[0x12400] == 1);  // KEYONEX must precede release.
        CHECK(b.arm.instructions == 35);
    }
}

TEST_CASE("manatee: status conversion keeps monitor reads and exceptional paths on ARM") {
    DriverBus b;
    b.synthetic();
    b.store(0xcb0, 0x12060);
    b.store(0xcfc, 0x12061);
    b.store(0xd44, 0x802810);
    b.store(0xd48, 0x12020);
    b.store(0xd4c, 0x802814);
    b.ram[0x12060] = 24;
    b.ram[0x12061] = 32;
    b.arm.set_reg(RN_LR, 0x1c0);
    REQUIRE(b.advance(0x93c, 117));
    CHECK(b.arm.next_pc() == 0x978);
    CHECK_FALSE(b.advance(0x978, 512));
    b.arm.set_reg(0, 0x8000);
    CHECK_FALSE(b.advance(0x97c, 512));
    b.arm.set_reg(0, 0x6042);
    REQUIRE(b.advance(0x97c, 94));
    CHECK(b.load(0x10000) == 0xbd000000);
    CHECK(b.arm.next_pc() == 0x1c0);
    for (const bool stream : {false, true}) {
        b.ram[0xadc] = stream ? 56 : 24;
        const Word record = stream ? 0x13800 : 0x12800;
        b.ram[record] = 1;
        b.ram[record + 61] = stream ? 0 : 8;
        b.store(record + (stream ? 36 : 44), 2048);
        REQUIRE(b.advance(0x93c, 126));
        CHECK(b.arm.reg(5) == record);
        CHECK_FALSE(b.advance(b.arm.next_pc(), 512));
        b.arm.set_reg(0, 0x8000);
        REQUIRE(b.advance(stream ? 0xa60 : 0x9e8, 41));
        CHECK(b.load(record + 24) == 1);
        CHECK_FALSE(b.advance(b.arm.next_pc(), 512));
        b.arm.set_reg(0, 64);
        REQUIRE(b.advance(stream ? 0xa78 : 0xa00, 256));
        CHECK(b.load(record + 28) == 64);
        CHECK(b.load(record + 32) == 2112);
        CHECK(b.load(record + 52) == (stream ? 128 : 32));
        CHECK(b.arm.next_pc() == 0x1c0);
    }
}

// The optional input is a private sound RAM image from the user's own run.
// No driver or game content is needed for the regular tests above.
TEST_CASE("manatee: compare transitions with ARM single steps" *
          doctest::skip(!std::getenv("DREAM_ARM7_MANATEE_TEST_RAM"))) {
    DriverBus fast, reference;
    std::ifstream input(std::getenv("DREAM_ARM7_MANATEE_TEST_RAM"), std::ios::binary);
    REQUIRE(input.read(reinterpret_cast<char*>(fast.aram()), 0x9000).good());
    REQUIRE(fast.native.identify(fast.aram()));
    std::mt19937 random(982);
    for (const Word pc : {0x198, 0x19c, 0x1a4, 0x1ac, 0x1b4, 0x1c0, 0x1d10, 0x2124, 0x93c, 0x97c,
                          0x9e8, 0xa60, 0xa00, 0xa78, 0x72f4, 0x7304, 0x7374}) {
        CAPTURE(pc);
        unsigned hits = 0;
        for (unsigned round = 0; round < 128; ++round) {
            auto& cpu = fast.arm;
            auto& ram = fast.ram;
            const auto random_word = [&] { return static_cast<Word>(random()); };
            for (unsigned reg = 0; reg < 15; ++reg) cpu.set_reg(reg, random_word());
            const Word slot = random_word() % 64;
            ram[0xadc] = static_cast<std::uint8_t>(slot);
            ram[0x12060] = static_cast<std::uint8_t>(random_word() % 65);
            ram[0x12061] = static_cast<std::uint8_t>(random_word() % (65 - ram[0x12060]));
            ram[0x228] = ram[0x22a] = 0;
            if (pc >= 0x97c && pc <= 0xa78) {
                const Word base = pc == 0x97c ? 0x10000 : pc <= 0xa00 ? 0x12800 : 0x13800;
                const Word voice = base + slot * 64;
                cpu.set_reg(0, round % 4 ? random_word() : 0x7f00);
                cpu.set_reg(5, voice);
                ram[voice] = static_cast<std::uint8_t>(round % 3 != 0);
                ram[voice + 61] = static_cast<std::uint8_t>(4 * (round % 4));
                for (Word offset : {24, 36, 44})
                    fast.store(voice + offset, random_word() >> (round % 32));
            } else if (pc >= 0x72f4) {
                const Word remaining = 1 + random_word() % 32;
                const Word addr = 0x12400 - remaining * 16;
                cpu.set_reg(10, addr);
                cpu.set_reg(11, remaining);
                cpu.set_reg(13, pc == 0x72f4 ? 0xb000 : 0xaff4);
                fast.store(0xaff4, addr);
                fast.store(0xaff8, remaining);
                fast.store(addr, round % 2 ? random_word() : 0);
                fast.store(0x7370, 0x14800 + (random_word() & 0x7f0));
            }
            Probe::enter(cpu, pc, 1 + static_cast<int>(random_word() % 512));
            dream::Checkpoint state;
            cpu.capture(state);
            dream::Checkpoint clone(state.image());
            reference.arm.capture(clone);
            clone.restore();
            std::memcpy(reference.aram(), fast.aram(), 0x15000);
            const auto before = cpu.instructions;
            if (fast.native.advance(cpu, fast.aram(), pc)) {
                ++hits;
                Probe::interpret(reference.arm, reference.aram(), cpu.instructions - before);
            } else {
                REQUIRE(cpu.instructions == before);
            }
            dream::Checkpoint a, b;
            cpu.capture(a);
            reference.arm.capture(b);
            REQUIRE(*a.image() == *b.image());
            REQUIRE(std::memcmp(fast.aram(), reference.aram(), 0x15000) == 0);
        }
        CHECK(hits != 0);
    }
}
